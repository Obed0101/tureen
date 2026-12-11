// macOS PAL: AppKit + WKWebView (macOS 11+ for WKScriptMessageHandlerWithReply).
//  - message channel: WKScriptMessageHandlerWithReply ("tureen")
//  - byte channel:    WKURLSchemeHandler on tureen://
// The standard-module services are in pal_cocoa_modules.mm.
#include <cstdio>
#include <map>
#include <set>
#include <string>

#include "pal_cocoa_internal.h"

struct tureen_reply {
  tureen_window *w;
  void (^handler)(id, NSString *);
};

struct tureen_scheme_request {
  tureen_window *w;
  id<WKURLSchemeTask> task;
  std::string url, method, body;
  bool stopped = false;
};

namespace {
tureen_pal_callbacks g_cb{};
bool g_inited = false;
bool g_stopped = false;
int g_exit_code = 0;
std::string g_scheme;
std::set<tureen_window *> g_windows;
std::map<uint64_t, NSTimer *> g_timers;
uint64_t g_next_timer = 1;

bool known(tureen_window *w) { return w && g_windows.count(w) && !w->closing; }
}  // namespace

bool tureen_cocoa_known(tureen_window *w) { return known(w); }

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
- (void)windowWillClose:(NSNotification *)note {
  tureen_window *w = self.w;
  if (!w || w->closing) return;
  w->closing = true;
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

static TureenSchemeHandler *g_scheme_handler;

extern "C" {

tureen_status tureen_pal_init(const tureen_pal_callbacks *cb) {
  if (!cb || !cb->on_message || !cb->on_scheme || !cb->on_navigate || !cb->on_close || !cb->on_document)
    return TUREEN_INVALID_ARGUMENT;
  if (g_inited) return TUREEN_ERROR;
  [NSApplication sharedApplication];
  [NSApp setActivationPolicy:NSApplicationActivationPolicyRegular];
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
  NSRect frame = NSMakeRect(0, 0, d->width > 0 ? d->width : 800, d->height > 0 ? d->height : 600);
  w->win = [[NSWindow alloc]
      initWithContentRect:frame
                styleMask:NSWindowStyleMaskTitled | NSWindowStyleMaskClosable | NSWindowStyleMaskMiniaturizable |
                          NSWindowStyleMaskResizable
                  backing:NSBackingStoreBuffered
                    defer:NO];
  w->win.releasedWhenClosed = NO;
  w->win.title = [NSString stringWithUTF8String:d->title ? d->title : "Tureen"];
  w->win.delegate = del;
  w->view = [[TureenWebView alloc] initWithFrame:frame configuration:cfg];
  w->view.tureenWindow = w;
  if (@available(macOS 13.3, *)) w->view.inspectable = d->devtools ? YES : NO;
  w->view.navigationDelegate = del;
  w->view.UIDelegate = del;
  w->view.autoresizingMask = NSViewWidthSizable | NSViewHeightSizable;
  w->win.contentView = w->view;
  [w->win center];
  // A hidden window keeps its WebView, which loads the page off screen.
  if (!d->hidden) [w->win makeKeyAndOrderFront:nil];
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
  return TUREEN_OK;
}

tureen_status tureen_pal_window_set_size(tureen_window *w, int width, int height) {
  if (!known(w) || width <= 0 || height <= 0) return TUREEN_INVALID_ARGUMENT;
  [w->win setContentSize:NSMakeSize(width, height)];
  return TUREEN_OK;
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
  return TUREEN_OK;
}

tureen_status tureen_pal_window_set_visible(tureen_window *w, int visible) {
  if (!known(w)) return TUREEN_INVALID_ARGUMENT;
  if (visible)
    [w->win orderFront:nil];
  else
    [w->win orderOut:nil];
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

tureen_status tureen_pal_scheme_body(tureen_scheme_request *r, const uint8_t **data, size_t *len) {
  if (!r || !data || !len) return TUREEN_INVALID_ARGUMENT;
  *data = reinterpret_cast<const uint8_t *>(r->body.data());
  *len = r->body.size();
  return TUREEN_OK;
}

tureen_status tureen_pal_scheme_finish(tureen_scheme_request *r, int status, const char *mime, const char *headers,
                                       const uint8_t *data, size_t len) {
  if (!r || !known(r->w) || !r->w->requests.erase(r)) return TUREEN_INVALID_ARGUMENT;
  if (!r->stopped) {
    // The status of the main document, for the update trial's first load.
    NSURLRequest *req = r->task.request;
    if (req.mainDocumentURL && [req.URL isEqual:req.mainDocumentURL]) r->w->main_status = status;
    NSMutableDictionary *h = [NSMutableDictionary dictionary];
    h[@"Content-Type"] = [NSString stringWithUTF8String:mime ? mime : "application/octet-stream"];
    h[@"Content-Length"] = [NSString stringWithFormat:@"%zu", len];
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

tureen_status tureen_pal_scheme_fail(tureen_scheme_request *r, int status, const char *reason) {
  const char *text = reason ? reason : "";
  return tureen_pal_scheme_finish(r, status, "text/plain", nullptr, reinterpret_cast<const uint8_t *>(text),
                                  strlen(text));
}

}  // extern "C"
