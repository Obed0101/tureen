// macOS PAL: AppKit + WKWebView (macOS 11+ for WKScriptMessageHandlerWithReply).
//  - message channel: WKScriptMessageHandlerWithReply ("tureen")
//  - byte channel:    WKURLSchemeHandler on tureen://
// The standard-module services are in pal_cocoa_modules.mm.
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <map>
#include <set>
#include <string>
#include <string_view>
#include <utility>

#include "pal_cocoa_internal.h"

struct tureen_reply {
  tureen_window *w;
  void (^handler)(id, NSString *);
};

struct tureen_scheme_request {
  tureen_window *w;
  id<WKURLSchemeTask> task;
  std::string url, method, body;
  std::map<std::string, std::string> headers;  // names lower-cased
  bool stopped = false;
};

namespace {
tureen_pal_callbacks g_cb{};
bool g_inited = false;
std::atomic<bool> g_stopped{false};  // Both post entry points run on worker threads too.
int g_exit_code = 0;
std::string g_scheme;
std::set<tureen_window *> g_windows;
std::map<uint64_t, NSTimer *> g_timers;
uint64_t g_next_timer = 1;

bool known(tureen_window *w) { return w && g_windows.count(w) && !w->closing; }

std::string lower_ascii(std::string_view s) {
  std::string out;
  out.reserve(s.size());
  for (char c : s)
    out.push_back(c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c);
  return out;
}
}  // namespace

bool tureen_cocoa_known(tureen_window *w) { return known(w); }

namespace {

// The Cocoa global screen space has its origin at the primary screen's
// bottom-left. Positions cross the PAL boundary in the GTK/Windows convention
// (top-left origin, y grows downward); these convert.
CGFloat screen_top() {
  NSArray<NSScreen *> *screens = NSScreen.screens;
  return screens.count ? NSMaxY(screens.firstObject.frame) : 0;
}

NSRect flipped_to_cocoa(int x, int y, int width, int height) {
  return NSMakeRect(x, screen_top() - y - height, width, height);
}

void cocoa_to_flipped(NSRect r, int *x, int *y) {
  if (x) *x = static_cast<int>(lround(r.origin.x));
  if (y) *y = static_cast<int>(lround(screen_top() - NSMaxY(r)));
}

NSColor *color_from_hex(const char *text) {
  if (!text || text[0] != '#') return nil;
  size_t n = std::strlen(text);
  if (n != 7 && n != 9) return nil;
  unsigned int rgba[4] = {0, 0, 0, 255};
  for (size_t i = 1; i < n; i += 2) {
    unsigned int v = 0;
    for (size_t j = 0; j < 2; j++) {
      char c = text[i + j];
      int d = c >= '0' && c <= '9' ? c - '0'
              : c >= 'a' && c <= 'f' ? c - 'a' + 10
              : c >= 'A' && c <= 'F' ? c - 'A' + 10
                                     : -1;
      if (d < 0) return nil;
      v = v * 16 + static_cast<unsigned int>(d);
    }
    rgba[(i - 1) / 2] = v;
  }
  return [NSColor colorWithSRGBRed:rgba[0] / 255.0
                             green:rgba[1] / 255.0
                              blue:rgba[2] / 255.0
                             alpha:rgba[3] / 255.0];
}

// The visible frame of the screen with the largest overlap with `want`, or
// the nearest screen when the rectangle is wholly off-screen.
NSRect work_area(int x, int y, int width, int height) {
  NSArray<NSScreen *> *screens = NSScreen.screens;
  if (!screens.count) return NSZeroRect;
  NSRect want = flipped_to_cocoa(x, y, width, height);
  NSScreen *best = screens.firstObject;
  double best_score = -1e18;
  for (NSScreen *s in screens) {
    NSRect vf = s.visibleFrame;
    NSRect inter = NSIntersectionRect(vf, want);
    double area = inter.size.width * inter.size.height;
    double dx = NSMidX(vf) - NSMidX(want);
    double dy = NSMidY(vf) - NSMidY(want);
    double score = area > 0 ? area : -std::sqrt(dx * dx + dy * dy);
    if (score > best_score) {
      best_score = score;
      best = s;
    }
  }
  NSRect vf = best.visibleFrame;
  return NSMakeRect(vf.origin.x, screen_top() - NSMaxY(vf), vf.size.width, vf.size.height);
}

// Keeps the titlebar reachable instead of forcing the whole frame inside the
// visible screen. A window can legitimately be as large as the screen (the
// app's 1440x900 window on a 1440x900 display is one), and clamping its origin
// to the visible frame then snaps it back to a fixed position after every
// drag. Only move the frame when fewer than kMinVisibleTitlebar points of the
// titlebar strip remain on screen. Returns true when the origin changed.
bool clamp_to_screen(tureen_window *w, NSRect *frame) {
  NSScreen *screen = w->win.screen ?: NSScreen.mainScreen;
  if (!screen) return false;
  NSRect vf = screen.visibleFrame;
  const CGFloat bar = MIN(kTureenTitlebarStrip, frame->size.height);
  if (bar <= 0) return false;
  const CGFloat min_visible_width = MIN(kTureenMinVisibleTitlebar, frame->size.width);
  NSRect titlebar = NSMakeRect(frame->origin.x, NSMaxY(*frame) - bar, frame->size.width, bar);
  NSRect inter = NSIntersectionRect(titlebar, vf);
  if (inter.size.width >= min_visible_width && inter.size.height >= bar - 0.5) return false;
  NSPoint o = frame->origin;
  if (NSMaxX(titlebar) < vf.origin.x + min_visible_width)
    o.x += (vf.origin.x + min_visible_width) - NSMaxX(titlebar);
  else if (NSMinX(titlebar) > NSMaxX(vf) - min_visible_width)
    o.x -= NSMinX(titlebar) - (NSMaxX(vf) - min_visible_width);
  if (NSMaxY(titlebar) < vf.origin.y + bar)
    o.y += (vf.origin.y + bar) - NSMaxY(titlebar);
  else if (NSMinY(titlebar) > NSMaxY(vf) - bar)
    o.y -= NSMinY(titlebar) - (NSMaxY(vf) - bar);
  bool changed = !NSEqualPoints(o, frame->origin);
  frame->origin = o;
  return changed;
}

void keep_on_screen(tureen_window *w) {
  // A zoomed window fills the visible frame, so clamping would force its
  // origin back and end an in-flight drag. Dragging is handled by the window
  // server; preventOverflow resumes for normal moves.
  if (!w->prevent_overflow || w->fixing_frame || w->dragging || w->win.isZoomed ||
      (w->win.styleMask & NSWindowStyleMaskFullScreen))
    return;
  NSRect frame = w->win.frame;
  if (!clamp_to_screen(w, &frame)) return;
  w->fixing_frame = true;
  [w->win setFrameOrigin:frame.origin];
  w->fixing_frame = false;
}

// The geometry getters must also work while the window closes: the core
// saves the final state from windowWillClose, before the struct is deleted.
bool present(tureen_window *w) { return w && g_windows.count(w) && w->win != nil; }

void window_moved(tureen_window *w) {
  if (g_cb.on_window_geometry) g_cb.on_window_geometry(g_cb.ctx, w);
}

// Captures the native title-bar geometry before the first inset. AppKit
// resets the button and container frames on a title change, a resize and
// leaving native fullscreen, but the native values stay the same, so a
// re-apply can reproduce the same absolute result from them.
void capture_traffic_light_defaults(tureen_window *w) {
  if (w->traffic_light_defaults_valid) return;
  NSButton *close = [w->win standardWindowButton:NSWindowCloseButton];
  if (!close) return;
  NSView *container = close.superview ? close.superview.superview : nil;
  if (!container) return;
  w->traffic_light_default_button_y = NSMinY(close.frame);
  w->traffic_light_defaults_valid = true;
}

// P5c: port of tao's inset_traffic_lights for a custom title bar. The three
// standard buttons sit in a title-bar view inside a container; raise the
// container to at least its native height, keep its top edge on the window
// top and move each button to x + i * spacing.
//
// This mirrors tao's inset_traffic_lights: only the container height grows,
// while the buttons keep their native y inside it. AppKit anchors the
// title-bar view at the bottom of the container, so the visible button offset
// from the window top grows by the same amount as the container. Compensating
// the button y would instead keep the native absolute offset and put the
// lights visibly too high for a 52 px custom titlebar (Tauri's result for the
// same value is lower).
//
// Idempotent: a re-apply after AppKit resets the frames recomputes the same
// values from the captured native geometry.
void apply_traffic_light_inset(tureen_window *w) {
  if (!w || !w->has_traffic_light_position || !w->win) return;
  NSButton *close = [w->win standardWindowButton:NSWindowCloseButton];
  NSButton *mini = [w->win standardWindowButton:NSWindowMiniaturizeButton];
  NSButton *zoom = [w->win standardWindowButton:NSWindowZoomButton];
  if (!close || !mini || !zoom) return;
  NSView *title_bar = close.superview;
  NSView *container = title_bar ? title_bar.superview : nil;
  if (!container) return;
  CGFloat spacing = NSMinX(mini.frame) - NSMinX(close.frame);
  if (spacing <= 0) return;
  capture_traffic_light_defaults(w);
  if (!w->traffic_light_defaults_valid) return;
  CGFloat height = NSHeight(close.frame) + static_cast<CGFloat>(w->traffic_light_y);
  NSRect bar = container.frame;
  bar.size.height = height;
  bar.origin.y = NSHeight(w->win.frame) - height;
  [container setFrame:bar];
  CGFloat button_y = w->traffic_light_default_button_y;
  NSArray<NSButton *> *buttons = @[ close, mini, zoom ];
  for (NSUInteger i = 0; i < buttons.count; i++) {
    NSRect r = buttons[i].frame;
    r.origin.x = static_cast<CGFloat>(w->traffic_light_x) + static_cast<CGFloat>(i) * spacing;
    r.origin.y = button_y;
    buttons[i].frame = r;
  }
}

}  // namespace

void tureen_cocoa_begin_window_drag(tureen_window *w) {
  if (!known(w)) return;
  if (w->drag_timer) {
    [w->drag_timer invalidate];
    w->drag_timer = nil;
  }
  // A zoomed window restores its normal size first, as a title-bar drag does.
  // Mark the drag before the unzoom so its resize and move notifications do
  // not clamp the frame either.
  w->dragging = true;
  if (w->win.isZoomed) [w->win zoom:nil];
}

void tureen_cocoa_start_window_drag(tureen_window *w, NSUInteger button_mask) {
  if (!known(w)) return;
  tureen_cocoa_begin_window_drag(w);
  w->drag_button_mask = button_mask ? button_mask : 1;
  // AppKit returns from performWindowDragWithEvent: right away and may never
  // deliver a mouseUp, so poll the pressed button instead. The timer keeps
  // the clamp off after the call returns and ends the drag on release.
  w->drag_timer = [NSTimer timerWithTimeInterval:0.05
                                        repeats:YES
                                          block:^(NSTimer *timer) {
                                            if (!known(w)) {
                                              [timer invalidate];
                                              return;
                                            }
                                            if (([NSEvent pressedMouseButtons] & w->drag_button_mask) != 0) return;
                                            tureen_cocoa_end_window_drag(w);
                                          }];
  [[NSRunLoop mainRunLoop] addTimer:w->drag_timer forMode:NSRunLoopCommonModes];
}

void tureen_cocoa_end_window_drag(tureen_window *w) {
  if (!known(w)) return;
  if (w->drag_timer) {
    [w->drag_timer invalidate];
    w->drag_timer = nil;
  }
  w->dragging = false;
  apply_traffic_light_inset(w);
  keep_on_screen(w);
}

@interface TureenSchemeHandler : NSObject <WKURLSchemeHandler>
@end

@interface TureenDelegate : NSObject <WKScriptMessageHandlerWithReply, WKNavigationDelegate, WKUIDelegate,
                                      NSWindowDelegate>
@property(nonatomic, assign) tureen_window *w;
@end

static tureen_window *window_for_view(WKWebView *view) {
  for (auto *w : g_windows)
    if (w->view == view && !w->closing) return w;
  return nullptr;
}

@implementation TureenSchemeHandler
- (void)webView:(WKWebView *)webView startURLSchemeTask:(id<WKURLSchemeTask>)task {
  tureen_window *w = window_for_view(webView);
  if (!w) {
    [task didFailWithError:[NSError errorWithDomain:NSURLErrorDomain code:NSURLErrorCancelled userInfo:nil]];
    return;
  }
  auto *r = new tureen_scheme_request{};
  r->w = w;
  r->task = task;
  r->url = task.request.URL.absoluteString.UTF8String ?: "";
  r->method = task.request.HTTPMethod.UTF8String ?: "GET";
  NSDictionary<NSString *, NSString *> *fields = task.request.allHTTPHeaderFields;
  for (NSString *name in fields) {
    std::string value = fields[name].UTF8String ?: "";
    r->headers.emplace(lower_ascii(name.UTF8String ?: ""), std::move(value));
  }
  NSData *body = task.request.HTTPBody;
  if (body) {
    r->body.assign(static_cast<const char *>(body.bytes), body.length);
  } else if (NSInputStream *in = task.request.HTTPBodyStream) {
    [in open];
    uint8_t buf[65536];
    NSInteger n;
    while ((n = [in read:buf maxLength:sizeof buf]) > 0) {
      r->body.append(reinterpret_cast<const char *>(buf), static_cast<size_t>(n));
      if (r->body.size() > (256u << 20)) break;
    }
    [in close];
  }
  w->requests.insert(r);
  g_cb.on_scheme(g_cb.ctx, w, r);
}
- (void)webView:(WKWebView *)webView stopURLSchemeTask:(id<WKURLSchemeTask>)task {
  // WebKit raises an exception if a stopped task is answered: mark it.
  tureen_window *w = window_for_view(webView);
  if (!w) return;
  for (auto *r : w->requests)
    if (r->task == task) r->stopped = true;
}
@end

@implementation TureenDelegate
- (void)userContentController:(WKUserContentController *)ucc
      didReceiveScriptMessage:(WKScriptMessage *)message
                 replyHandler:(void (^)(id, NSString *))replyHandler {
  tureen_window *w = self.w;
  if (!known(w)) {
    replyHandler(nil, @"window closed");
    return;
  }
  WKSecurityOrigin *o = message.frameInfo.securityOrigin;
  std::string origin = std::string(o.protocol.UTF8String ?: "") + "://" + (o.host.UTF8String ?: "");
  if (o.port) origin += ":" + std::to_string(o.port);
  NSString *body = [message.body isKindOfClass:[NSString class]] ? message.body : @"";
  NSData *data = [body dataUsingEncoding:NSUTF8StringEncoding];
  auto *r = new tureen_reply{w, [replyHandler copy]};
  w->replies.insert(r);
  g_cb.on_message(g_cb.ctx, w, origin.c_str(), static_cast<const uint8_t *>(data.bytes), data.length, r);
}
- (void)webView:(WKWebView *)webView
    decidePolicyForNavigationAction:(WKNavigationAction *)action
                    decisionHandler:(void (^)(WKNavigationActionPolicy))decisionHandler {
  tureen_window *w = self.w;
  const char *url = action.request.URL.absoluteString.UTF8String ?: "";
  bool allow = known(w) && action.targetFrame != nil && g_cb.on_navigate(g_cb.ctx, w, url);
  decisionHandler(allow ? WKNavigationActionPolicyAllow : WKNavigationActionPolicyCancel);
}
- (void)webView:(WKWebView *)webView didCommitNavigation:(WKNavigation *)navigation {
  if (known(self.w)) g_cb.on_document(g_cb.ctx, self.w);
}
// Update trial: the first main-document load must succeed with a 2xx
// response from the app origin.
- (void)webView:(WKWebView *)webView
    decidePolicyForNavigationResponse:(WKNavigationResponse *)response
                      decisionHandler:(void (^)(WKNavigationResponsePolicy))decisionHandler {
  tureen_window *w = self.w;
  // WebKit may hand over a plain NSURLResponse for a custom scheme; then
  // tureen_pal_scheme_finish has already recorded the status.
  if (known(w) && response.forMainFrame && [response.response isKindOfClass:NSHTTPURLResponse.class])
    w->main_status = static_cast<int>(static_cast<NSHTTPURLResponse *>(response.response).statusCode);
  decisionHandler(WKNavigationResponsePolicyAllow);
}
static void finish_initial_load(tureen_window *w, bool ok) {
  if (!w || !w->initial_load) return;
  auto callback = w->initial_load;
  w->initial_load = nullptr;
  if (!known(w)) return;
  NSURL *url = w->view.URL;
  std::string origin = std::string(url.scheme.UTF8String ?: "") + "://" + (url.host.UTF8String ?: "");
  ok = ok && w->main_status >= 200 && w->main_status < 300 && origin == g_scheme + "://app";
  if (!ok) std::fprintf(stderr, "tureen: first page load: status %d, origin %s\n", w->main_status, origin.c_str());
  callback(ok);
}
- (void)webView:(WKWebView *)webView didFinishNavigation:(WKNavigation *)navigation {
  finish_initial_load(self.w, true);
}
- (void)webView:(WKWebView *)webView didFailNavigation:(WKNavigation *)navigation withError:(NSError *)error {
  finish_initial_load(self.w, false);
}
- (void)webView:(WKWebView *)webView
    didFailProvisionalNavigation:(WKNavigation *)navigation
                       withError:(NSError *)error {
  finish_initial_load(self.w, false);
}
- (WKWebView *)webView:(WKWebView *)webView
    createWebViewWithConfiguration:(WKWebViewConfiguration *)configuration
               forNavigationAction:(WKNavigationAction *)action
                    windowFeatures:(WKWindowFeatures *)features {
  return nil;  // no popups in Phase 2
}
- (void)webView:(WKWebView *)webView
    requestMediaCapturePermissionForOrigin:(WKSecurityOrigin *)origin
                          initiatedByFrame:(WKFrameInfo *)frame
                                      type:(WKMediaCaptureType)type
                           decisionHandler:(void (^)(WKPermissionDecision))decisionHandler API_AVAILABLE(macos(12.0)) {
  decisionHandler(WKPermissionDecisionDeny);
}
- (void)windowDidBecomeKey:(NSNotification *)note {
  if (known(self.w)) tureen_cocoa_window_key(self.w);
}
// Window state (P5a): a move or resize starts the core's debounced save.
// preventOverflow keeps the frame inside the visible screen.
- (void)windowDidMove:(NSNotification *)note {
  tureen_window *w = self.w;
  if (!known(w)) return;
  keep_on_screen(w);
  window_moved(w);
}
- (void)windowDidResize:(NSNotification *)note {
  tureen_window *w = self.w;
  if (!known(w)) return;
  // AppKit can reset the title-bar container and button frames on a resize.
  apply_traffic_light_inset(w);
  window_moved(w);
}
- (void)windowDidChangeScreen:(NSNotification *)note {
  tureen_window *w = self.w;
  if (!known(w)) return;
  keep_on_screen(w);
  window_moved(w);
}
// Leaving native fullscreen resets the title-bar frames: re-inset the
// traffic lights (P5c).
- (void)windowDidExitFullScreen:(NSNotification *)note {
  if (known(self.w)) apply_traffic_light_inset(self.w);
}
// The close button, Cmd+W and performClose: end here. The core decides
// whether a guarded window stays open; [NSWindow close] (the force path)
// does not ask this question.
- (BOOL)windowShouldClose:(NSWindow *)sender {
  tureen_window *w = self.w;
  if (!known(w) || !g_cb.on_close_request) return YES;
  return g_cb.on_close_request(g_cb.ctx, w) != 0 ? YES : NO;
}
- (void)windowWillClose:(NSNotification *)note {
  tureen_window *w = self.w;
  if (!w || w->closing) return;
  w->closing = true;
  if (w->drag_timer) {
    [w->drag_timer invalidate];
    w->drag_timer = nil;
  }
  tureen_cocoa_window_closing(w);  // fails pending dialogs and menus
  g_cb.on_close(g_cb.ctx, w);
  for (auto *r : w->replies) {
    r->handler(nil, @"window closed");
    delete r;
  }
  for (auto *r : w->requests) {
    if (!r->stopped)
      [r->task didFailWithError:[NSError errorWithDomain:NSURLErrorDomain code:NSURLErrorCancelled userInfo:nil]];
    delete r;
  }
  w->replies.clear();
  w->requests.clear();
  [w->view.configuration.userContentController removeScriptMessageHandlerForName:@"tureen"
                                                                     contentWorld:WKContentWorld.pageWorld];
  w->view.navigationDelegate = nil;
  w->view.UIDelegate = nil;
  w->view.tureenWindow = nullptr;
  w->win.delegate = nil;
  g_windows.erase(w);
  self.w = nullptr;
  delete w;
}
@end

// The PAL owns the application delegate so the platform terminate path
// (Cmd+Q, Dock quit, applicationShouldTerminate:) asks the core. The delegate
// never stops the loop itself: the core calls tureen_pal_quit when every
// guarded window allows, then this returns NSTerminateCancel because the
// runtime owns the stop.
@interface TureenAppDelegate : NSObject <NSApplicationDelegate>
@end

static TureenAppDelegate *g_app_delegate = nil;

@implementation TureenAppDelegate
- (NSApplicationTerminateReply)applicationShouldTerminate:(NSApplication *)sender {
  if (!g_cb.on_quit_request) return NSTerminateNow;
  g_cb.on_quit_request(g_cb.ctx);
  return NSTerminateCancel;
}
// Closing the last window ends the app through the core's last-window path,
// not through AppKit, so window cleanup and the quit gate run first.
- (BOOL)applicationShouldTerminateAfterLastWindowClosed:(NSApplication *)sender {
  return NO;
}
@end

static TureenSchemeHandler *g_scheme_handler;

#include "../post_main.h"

bool tureen::pal::post_owned(std::function<void()> call) {
  if (g_stopped || !call) return false;
  dispatch_async(dispatch_get_main_queue(), ^{ call(); });
  return true;
}

extern "C" {

tureen_status tureen_pal_init(const tureen_pal_callbacks *cb) {
  if (!cb || !cb->on_message || !cb->on_scheme || !cb->on_navigate || !cb->on_close || !cb->on_document)
    return TUREEN_INVALID_ARGUMENT;
  if (g_inited) return TUREEN_ERROR;
  [NSApplication sharedApplication];
  [NSApp setActivationPolicy:NSApplicationActivationPolicyRegular];
  if (!g_app_delegate) g_app_delegate = [TureenAppDelegate new];
  NSApp.delegate = g_app_delegate;
  g_cb = *cb;
  g_inited = true;
  return TUREEN_OK;
}

int tureen_pal_run(void) {
  if (!g_inited) return 1;
  if (!g_stopped) {
    [NSApp activateIgnoringOtherApps:YES];
    [NSApp run];
  }
  g_stopped = true;
  return g_exit_code;
}

void tureen_pal_quit(int code) {
  g_exit_code = code;
  g_stopped = true;
  [NSApp stop:nil];
  // stop: takes effect after the next event: post an empty one.
  NSEvent *e = [NSEvent otherEventWithType:NSEventTypeApplicationDefined
                                  location:NSZeroPoint
                             modifierFlags:0
                                 timestamp:0
                              windowNumber:0
                                   context:nil
                                   subtype:0
                                     data1:0
                                     data2:0];
  [NSApp postEvent:e atStart:YES];
}

tureen_status tureen_pal_post_main(tureen_main_fn fn, void *arg) {
  if (!fn) return TUREEN_INVALID_ARGUMENT;
  if (g_stopped) return TUREEN_ERROR;
  dispatch_async_f(dispatch_get_main_queue(), arg, fn);
  return TUREEN_OK;
}

uint64_t tureen_pal_timer_start(uint32_t ms, tureen_main_fn fn, void *arg) {
  if (!fn) return 0;
  uint64_t id = g_next_timer++;
  NSTimer *t = [NSTimer timerWithTimeInterval:ms / 1000.0
                                      repeats:NO
                                        block:^(NSTimer *) {
                                          g_timers.erase(id);
                                          fn(arg);
                                        }];
  [[NSRunLoop mainRunLoop] addTimer:t forMode:NSRunLoopCommonModes];
  g_timers[id] = t;
  return id;
}

void tureen_pal_timer_cancel(uint64_t timer) {
  auto it = g_timers.find(timer);
  if (it == g_timers.end()) return;
  [it->second invalidate];
  g_timers.erase(it);
}

int64_t tureen_pal_now_ns(void) { return static_cast<int64_t>(clock_gettime_nsec_np(CLOCK_UPTIME_RAW)); }

tureen_status tureen_pal_scheme_register(const char *scheme) {
  if (!g_inited || !scheme || !*scheme) return TUREEN_INVALID_ARGUMENT;
  if (!g_scheme.empty()) return TUREEN_ERROR;
  g_scheme = scheme;
  g_scheme_handler = [TureenSchemeHandler new];
  return TUREEN_OK;
}

tureen_status tureen_pal_window_create(const tureen_window_desc *d, tureen_window **out) {
  if (!g_inited || !d || !out || !d->url || g_scheme.empty()) return TUREEN_INVALID_ARGUMENT;
  auto *w = new tureen_window{};
  w->initial_load = d->initial_load;
  TureenDelegate *del = [TureenDelegate new];
  del.w = w;
  w->delegate = del;
  WKWebViewConfiguration *cfg = [WKWebViewConfiguration new];
  [cfg setURLSchemeHandler:g_scheme_handler forURLScheme:[NSString stringWithUTF8String:g_scheme.c_str()]];
  WKUserContentController *ucc = cfg.userContentController;
  [ucc addScriptMessageHandlerWithReply:del contentWorld:WKContentWorld.pageWorld name:@"tureen"];
  if (d->init_js && d->init_js_len) {
    NSString *src = [[NSString alloc] initWithBytes:d->init_js length:d->init_js_len encoding:NSUTF8StringEncoding];
    WKUserScript *us = [[WKUserScript alloc] initWithSource:src
                                              injectionTime:WKUserScriptInjectionTimeAtDocumentStart
                                           forMainFrameOnly:YES];
    [ucc addUserScript:us];
  }
  cfg.preferences.javaScriptCanOpenWindowsAutomatically = NO;
  if (d->devtools) [cfg.preferences setValue:@YES forKey:@"developerExtrasEnabled"];
  int width = d->width > 0 ? d->width : 800;
  int height = d->height > 0 ? d->height : 600;
  bool chromeless = d->title_bar_style == TUREEN_TITLE_BAR_HIDDEN || d->title_bar_style == TUREEN_TITLE_BAR_OVERLAY;
  NSWindowStyleMask mask = NSWindowStyleMaskTitled | NSWindowStyleMaskClosable | NSWindowStyleMaskMiniaturizable |
                           NSWindowStyleMaskResizable;
  if (chromeless) mask |= NSWindowStyleMaskFullSizeContentView;
  NSRect frame = NSMakeRect(0, 0, width, height);
  w->win = [[NSWindow alloc] initWithContentRect:frame
                                       styleMask:mask
                                         backing:NSBackingStoreBuffered
                                           defer:NO];
  w->win.releasedWhenClosed = NO;
  w->win.title = [NSString stringWithUTF8String:d->title ? d->title : "Tureen"];
  w->win.delegate = del;
  w->prevent_overflow = d->prevent_overflow != 0;
  w->has_traffic_light_position = d->has_traffic_light_position != 0;
  w->traffic_light_x = d->traffic_light_x;
  w->traffic_light_y = d->traffic_light_y;
  // Custom chrome: draw the page under a transparent title bar. The traffic
  // lights stay; the title text is hidden for hidden/overlay and hiddenTitle.
  if (chromeless) w->win.titlebarAppearsTransparent = YES;
  if (d->hidden_title || chromeless) w->win.titleVisibility = NSWindowTitleHidden;
  if (d->min_width > 0 || d->min_height > 0)
    w->win.contentMinSize = NSMakeSize(d->min_width > 0 ? d->min_width : 0, d->min_height > 0 ? d->min_height : 0);
  NSColor *background = color_from_hex(d->background_color);
  if (background) {
    w->win.backgroundColor = background;
  }
  if (d->theme == TUREEN_THEME_DARK)
    w->win.appearance = [NSAppearance appearanceNamed:NSAppearanceNameDarkAqua];
  else if (d->theme == TUREEN_THEME_LIGHT)
    w->win.appearance = [NSAppearance appearanceNamed:NSAppearanceNameAqua];
  // Like wry's WryWebViewParent, keep the WKWebView as a child of a plain
  // content view instead of making it the content view itself. AppKit's
  // native titlebar drag starts from the content view; a WKWebView there
  // swallows part of the titlebar gesture, which leaves only the strip below
  // the raised title-bar container draggable in a custom titlebar.
  NSView *content = [[NSView alloc] initWithFrame:frame];
  content.autoresizingMask = NSViewWidthSizable | NSViewHeightSizable;
  w->view = [[TureenWebView alloc] initWithFrame:content.bounds configuration:cfg];
  w->view.tureenWindow = w;
  if (@available(macOS 13.3, *)) w->view.inspectable = d->devtools ? YES : NO;
  w->view.navigationDelegate = del;
  w->view.UIDelegate = del;
  w->view.autoresizingMask = NSViewWidthSizable | NSViewHeightSizable;
  if (background) w->view.underPageBackgroundColor = background;
  [content addSubview:w->view];
  w->win.contentView = content;
  // Apply the restored position, or center; both before the first show.
  if (d->has_position) {
    NSRect f = w->win.frame;
    f.origin = NSMakePoint(d->x, screen_top() - d->y - f.size.height);
    [w->win setFrameOrigin:f.origin];
  } else if (d->center) {
    [w->win center];
  }
  if (w->prevent_overflow) keep_on_screen(w);
  // Capture the native button geometry before the first inset, so later
  // re-applies keep the same absolute vertical offset.
  if (w->has_traffic_light_position) capture_traffic_light_defaults(w);
  if (d->maximized) [w->win zoom:nil];
  // Apply before and after the first show: the inset is ready on the first
  // frame, and a layout pass during the show cannot leave the default frames.
  apply_traffic_light_inset(w);
  // A hidden window keeps its WebView, which loads the page off screen. A
  // dev app launched from a terminal is not active yet; without activating,
  // the first menu-bar click only activates the app and does not open the
  // menu, which looks like an unresponsive menu bar.
  if (!d->hidden) {
    [NSApp activateIgnoringOtherApps:YES];
    [w->win makeKeyAndOrderFront:nil];
  }
  apply_traffic_light_inset(w);
  g_windows.insert(w);
  NSURL *url = [NSURL URLWithString:[NSString stringWithUTF8String:d->url]];
  // Load from the main loop so the core registers the window first.
  dispatch_async(dispatch_get_main_queue(), ^{
    if (known(w)) [w->view loadRequest:[NSURLRequest requestWithURL:url]];
  });
  *out = w;
  return TUREEN_OK;
}

tureen_status tureen_pal_window_close(tureen_window *w) {
  if (!known(w)) return TUREEN_INVALID_ARGUMENT;
  [w->win close];  // windowWillClose -> on_close
  return TUREEN_OK;
}

tureen_status tureen_pal_window_set_title(tureen_window *w, const char *title) {
  if (!known(w) || !title) return TUREEN_INVALID_ARGUMENT;
  w->win.title = [NSString stringWithUTF8String:title] ?: @"";
  // AppKit resets the title-bar frames on a title change.
  apply_traffic_light_inset(w);
  return TUREEN_OK;
}

tureen_status tureen_pal_window_set_size(tureen_window *w, int width, int height) {
  if (!known(w) || width <= 0 || height <= 0) return TUREEN_INVALID_ARGUMENT;
  [w->win setContentSize:NSMakeSize(width, height)];
  return TUREEN_OK;
}

tureen_status tureen_pal_window_set_theme(tureen_window *w, int theme) {
  if (!known(w)) return TUREEN_INVALID_ARGUMENT;
  switch (theme) {
    case TUREEN_THEME_SYSTEM:
      w->win.appearance = nil;  // inherit the app/system appearance
      return TUREEN_OK;
    case TUREEN_THEME_LIGHT:
      w->win.appearance = [NSAppearance appearanceNamed:NSAppearanceNameAqua];
      return TUREEN_OK;
    case TUREEN_THEME_DARK:
      w->win.appearance = [NSAppearance appearanceNamed:NSAppearanceNameDarkAqua];
      return TUREEN_OK;
    default:
      return TUREEN_INVALID_ARGUMENT;
  }
}

tureen_status tureen_pal_window_get_size(tureen_window *w, int *width, int *height) {
  if (!known(w) || !width || !height) return TUREEN_INVALID_ARGUMENT;
  NSRect r = [w->win contentRectForFrameRect:w->win.frame];
  *width = static_cast<int>(r.size.width);
  *height = static_cast<int>(r.size.height);
  return TUREEN_OK;
}

tureen_status tureen_pal_window_focus(tureen_window *w) {
  if (!known(w)) return TUREEN_INVALID_ARGUMENT;
  [w->win makeKeyAndOrderFront:nil];
  [NSApp activateIgnoringOtherApps:YES];
  apply_traffic_light_inset(w);
  return TUREEN_OK;
}

tureen_status tureen_pal_window_set_visible(tureen_window *w, int visible) {
  if (!known(w)) return TUREEN_INVALID_ARGUMENT;
  if (visible) {
    [NSApp activateIgnoringOtherApps:YES];
    [w->win orderFront:nil];
    apply_traffic_light_inset(w);
  } else {
    [w->win orderOut:nil];
  }
  return TUREEN_OK;
}

tureen_status tureen_pal_window_get_position(tureen_window *w, int *x, int *y) {
  if (!present(w) || !x || !y) return TUREEN_INVALID_ARGUMENT;
  cocoa_to_flipped(w->win.frame, x, y);
  return TUREEN_OK;
}

tureen_status tureen_pal_window_set_position(tureen_window *w, int x, int y) {
  if (!known(w)) return TUREEN_INVALID_ARGUMENT;
  NSRect frame = w->win.frame;
  frame.origin = NSMakePoint(x, screen_top() - y - frame.size.height);
  if (w->prevent_overflow) clamp_to_screen(w, &frame);
  w->fixing_frame = true;
  [w->win setFrameOrigin:frame.origin];
  w->fixing_frame = false;
  return TUREEN_OK;
}

tureen_status tureen_pal_window_start_drag(tureen_window *w) {
  if (!known(w)) return TUREEN_INVALID_ARGUMENT;
  // The call arrives over IPC after the page's mousedown handler. By then
  // currentEvent may already be a drag/gesture event or nil, which used to
  // make a click-and-hold drag work only intermittently. While a mouse button
  // is actually held, synthesize the mouse-down AppKit expects at the current
  // pointer, as tao's drag_window does. With no button pressed there is no
  // gesture to start.
  NSEvent *event = NSApp.currentEvent;
  NSUInteger pressed = [NSEvent pressedMouseButtons];
  NSUInteger button_mask = 0;
  if (event) {
    if (event.type == NSEventTypeLeftMouseDown) button_mask = 1;
    else if (event.type == NSEventTypeRightMouseDown) button_mask = 2;
    else if (event.type == NSEventTypeOtherMouseDown) button_mask = 4;
  }
  if (!button_mask) {
    if (pressed == 0) return TUREEN_UNSUPPORTED;
    button_mask = (pressed & 1) ? 1 : (pressed & 2) ? 2 : 4;
    NSEventType down = button_mask == 1   ? NSEventTypeLeftMouseDown
                       : button_mask == 2 ? NSEventTypeRightMouseDown
                                          : NSEventTypeOtherMouseDown;
    event = [NSEvent mouseEventWithType:down
                               location:[NSEvent mouseLocation]
                          modifierFlags:[NSEvent modifierFlags]
                              timestamp:[NSProcessInfo processInfo].systemUptime
                           windowNumber:w->win.windowNumber
                                context:nil
                            eventNumber:0
                             clickCount:1
                               pressure:1.0];
    if (!event) return TUREEN_UNSUPPORTED;
  }
  tureen_cocoa_start_window_drag(w, button_mask);
  [w->win performWindowDragWithEvent:event];
  // AppKit returns right away and may not send a mouseUp; the release watcher
  // started above keeps the drag state until the button is released.
  return TUREEN_OK;
}

tureen_status tureen_pal_window_set_maximized(tureen_window *w, int maximized) {
  if (!known(w)) return TUREEN_INVALID_ARGUMENT;
  bool want = maximized != 0;
  if (want != w->win.isZoomed) [w->win zoom:nil];
  return TUREEN_OK;
}

tureen_status tureen_pal_window_get_maximized(tureen_window *w, int *maximized) {
  if (!present(w) || !maximized) return TUREEN_INVALID_ARGUMENT;
  *maximized = w->win.isZoomed ? 1 : 0;
  return TUREEN_OK;
}

tureen_status tureen_pal_window_get_fullscreen(tureen_window *w, int *fullscreen) {
  if (!present(w) || !fullscreen) return TUREEN_INVALID_ARGUMENT;
  *fullscreen = (w->win.styleMask & NSWindowStyleMaskFullScreen) != 0 ? 1 : 0;
  return TUREEN_OK;
}

tureen_status tureen_pal_window_get_decorations(tureen_window *w, int *decorations) {
  if (!present(w) || !decorations) return TUREEN_INVALID_ARGUMENT;
  *decorations = (w->win.styleMask & NSWindowStyleMaskTitled) != 0 ? 1 : 0;
  return TUREEN_OK;
}

tureen_status tureen_pal_screen_work_area(int x, int y, int width, int height, int *area_x, int *area_y,
                                          int *area_width, int *area_height) {
  if (!area_x || !area_y || !area_width || !area_height) return TUREEN_INVALID_ARGUMENT;
  NSRect area = work_area(x, y, width, height);
  if (area.size.width <= 0 || area.size.height <= 0) return TUREEN_UNSUPPORTED;
  *area_x = static_cast<int>(lround(area.origin.x));
  *area_y = static_cast<int>(lround(area.origin.y));
  *area_width = static_cast<int>(lround(area.size.width));
  *area_height = static_cast<int>(lround(area.size.height));
  return TUREEN_OK;
}

// Dev runtime screenshots are implemented on Linux only (Phase 4).
const char *tureen_pal_webview_version(void) { return "WKWebView"; }

tureen_status tureen_pal_window_snapshot(tureen_window *, tureen_snapshot_done, void *) {
  return TUREEN_UNSUPPORTED;
}

tureen_status tureen_pal_webview_eval(tureen_window *w, const char *js, size_t len) {
  if (!known(w) || !js) return TUREEN_INVALID_ARGUMENT;
  NSString *src = [[NSString alloc] initWithBytes:js length:len encoding:NSUTF8StringEncoding];
  if (!src) return TUREEN_INVALID_ARGUMENT;
  [w->view evaluateJavaScript:src completionHandler:nil];
  return TUREEN_OK;
}

tureen_status tureen_pal_webview_post(tureen_window *w, const uint8_t *json, size_t len) {
  if (!json) return TUREEN_INVALID_ARGUMENT;
  std::string js = "window.__tureen_recv&&window.__tureen_recv(";
  js.append(reinterpret_cast<const char *>(json), len);
  js += ");";
  return tureen_pal_webview_eval(w, js.data(), js.size());
}

tureen_status tureen_pal_reply(tureen_reply *r, const uint8_t *json, size_t len) {
  if (!r || !known(r->w) || !r->w->replies.erase(r)) return TUREEN_INVALID_ARGUMENT;
  NSString *s = [[NSString alloc] initWithBytes:json length:len encoding:NSUTF8StringEncoding];
  r->handler(s ?: @"null", nil);
  delete r;
  return TUREEN_OK;
}

const char *tureen_pal_scheme_url(tureen_scheme_request *r) { return r ? r->url.c_str() : nullptr; }
const char *tureen_pal_scheme_method(tureen_scheme_request *r) { return r ? r->method.c_str() : nullptr; }
const char *tureen_pal_scheme_header(tureen_scheme_request *r, const char *name) {
  if (!r || !name) return nullptr;
  auto it = r->headers.find(lower_ascii(name));
  return it == r->headers.end() ? nullptr : it->second.c_str();
}

tureen_status tureen_pal_scheme_body(tureen_scheme_request *r, const uint8_t **data, size_t *len) {
  if (!r || !data || !len) return TUREEN_INVALID_ARGUMENT;
  *data = reinterpret_cast<const uint8_t *>(r->body.data());
  *len = r->body.size();
  return TUREEN_OK;
}

namespace {
NSMutableDictionary *scheme_response_headers(const char *mime, const char *headers, uint64_t length) {
  NSMutableDictionary *h = [NSMutableDictionary dictionary];
  h[@"Content-Type"] = [NSString stringWithUTF8String:(mime ? mime : "application/octet-stream")];
  h[@"Content-Length"] = [NSString stringWithFormat:@"%llu", static_cast<unsigned long long>(length)];
  h[@"Cache-Control"] = @"no-store";
  h[@"Cross-Origin-Resource-Policy"] = @"same-origin";
  if (headers) {
    std::string all(headers);
    size_t pos = 0;
    while (pos < all.size()) {
      size_t nl = all.find('\n', pos);
      if (nl == std::string::npos) nl = all.size();
      std::string line = all.substr(pos, nl - pos);
      size_t colon = line.find(": ");
      if (colon != std::string::npos)
        h[[NSString stringWithUTF8String:line.substr(0, colon).c_str()]] =
            [NSString stringWithUTF8String:line.substr(colon + 2).c_str()];
      pos = nl + 1;
    }
  }
  return h;
}
}  // namespace

tureen_status tureen_pal_scheme_finish(tureen_scheme_request *r, int status, const char *mime, const char *headers,
                                       const uint8_t *data, size_t len) {
  if (!r || !known(r->w) || !r->w->requests.erase(r)) return TUREEN_INVALID_ARGUMENT;
  if (!r->stopped) {
    // The status of the main document, for the update trial's first load.
    NSURLRequest *req = r->task.request;
    if (req.mainDocumentURL && [req.URL isEqual:req.mainDocumentURL]) r->w->main_status = status;
    NSMutableDictionary *h = scheme_response_headers(mime, headers, len);
    NSHTTPURLResponse *resp = [[NSHTTPURLResponse alloc] initWithURL:r->task.request.URL
                                                           statusCode:status
                                                          HTTPVersion:@"HTTP/1.1"
                                                         headerFields:h];
    [r->task didReceiveResponse:resp];
    if (len) [r->task didReceiveData:[NSData dataWithBytes:data length:len]];
    [r->task didFinish];
  }
  delete r;
  return TUREEN_OK;
}

tureen_status tureen_pal_scheme_finish_stream(tureen_scheme_request *r, int status, const char *mime,
                                              const char *headers, uint64_t length, tureen_scheme_read read,
                                              void *ctx, tureen_scheme_release release) {
  if (!release) return TUREEN_INVALID_ARGUMENT;
  if (!r || !read || !known(r->w) || !r->w->requests.erase(r)) {
    release(ctx);
    return TUREEN_INVALID_ARGUMENT;
  }
  if (!r->stopped) {
    NSURLRequest *req = r->task.request;
    if (req.mainDocumentURL && [req.URL isEqual:req.mainDocumentURL]) r->w->main_status = status;
    NSMutableDictionary *h = scheme_response_headers(mime, headers, length);
    NSHTTPURLResponse *resp = [[NSHTTPURLResponse alloc] initWithURL:r->task.request.URL
                                                           statusCode:status
                                                          HTTPVersion:@"HTTP/1.1"
                                                         headerFields:h];
    [r->task didReceiveResponse:resp];
    uint8_t buf[65536];
    uint64_t off = 0;
    bool ok = true;
    while (off < length && !r->stopped) {
      size_t want = static_cast<size_t>(std::min<uint64_t>(sizeof buf, length - off));
      size_t got = read(ctx, off, buf, want);
      if (!got || got > want) {
        ok = false;
        break;
      }
      [r->task didReceiveData:[NSData dataWithBytes:buf length:got]];
      off += got;
    }
    if (!r->stopped) {
      if (ok)
        [r->task didFinish];
      else
        [r->task didFailWithError:[NSError errorWithDomain:NSURLErrorDomain
                                                      code:NSURLErrorCannotDecodeContentData
                                                  userInfo:nil]];
    }
  }
  release(ctx);
  delete r;
  return TUREEN_OK;
}

tureen_status tureen_pal_scheme_fail(tureen_scheme_request *r, int status, const char *reason) {
  const char *text = reason ? reason : "";
  return tureen_pal_scheme_finish(r, status, "text/plain", nullptr, reinterpret_cast<const uint8_t *>(text),
                                  strlen(text));
}

}  // extern "C"
