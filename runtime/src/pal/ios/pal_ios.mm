// UIKit owns the event loop. The single scene attaches the core's window.
#import <UIKit/UIKit.h>
#import <WebKit/WebKit.h>

#include <algorithm>
#include <atomic>
#include <cstring>
#include <map>
#include <set>
#include <string>
#include <string_view>
#include <utility>

#include "tureen/pal.h"
#include "../post_main.h"

extern UIWindowScene *tureen_ios_scene();
extern int tureen_ios_application_main();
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

@class TureenDelegate;

struct tureen_window {
  UIWindow *win = nil;
  WKWebView *view = nil;
  TureenDelegate *delegate = nil;
  bool closing = false;
  std::set<tureen_reply *> replies;
  std::set<tureen_scheme_request *> requests;
};

namespace {
tureen_pal_callbacks g_cb{};
bool g_inited = false;
std::atomic<bool> g_stopped{false};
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

@interface TureenSchemeHandler : NSObject <WKURLSchemeHandler>
@end

@interface TureenDelegate : NSObject <WKScriptMessageHandlerWithReply, WKNavigationDelegate, WKUIDelegate>
@property(nonatomic, assign) tureen_window *w;
@end

static tureen_window *window_for_view(WKWebView *view) {
  for (auto *w : g_windows)
    if (w->view == view && !w->closing) return w;
  return nullptr;
}

@implementation TureenSchemeHandler
- (void)webView:(WKWebView *)view startURLSchemeTask:(id<WKURLSchemeTask>)task {
  auto *w = window_for_view(view);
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
  w->requests.insert(r);
  constexpr size_t max = 256u << 20;
  NSData *data = task.request.HTTPBody;
  if (data.length > max) {
    tureen_pal_scheme_fail(r, 413, "request body too large");
    return;
  }
  if (data.length) {
    r->body.assign(static_cast<const char *>(data.bytes), data.length);
  } else if (NSInputStream *stream = task.request.HTTPBodyStream) {
    [stream open];
    uint8_t bytes[16384];
    NSInteger n;
    while ((n = [stream read:bytes maxLength:sizeof bytes]) > 0 && size_t(n) <= max - r->body.size())
      r->body.append(reinterpret_cast<const char *>(bytes), size_t(n));
    [stream close];
    if (n != 0) {
      tureen_pal_scheme_fail(r, n > 0 ? 413 : 400, "cannot read request body");
      return;
    }
  }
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
  if (!known(w) || !message.frameInfo.isMainFrame) {
    replyHandler(nil, @"inactive frame");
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
  bool allow = known(w) && action.targetFrame.isMainFrame && g_cb.on_navigate(g_cb.ctx, w, url);
  decisionHandler(allow ? WKNavigationActionPolicyAllow : WKNavigationActionPolicyCancel);
}
- (void)webView:(WKWebView *)webView didCommitNavigation:(WKNavigation *)navigation {
  if (known(self.w)) g_cb.on_document(g_cb.ctx, self.w);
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
                           decisionHandler:(void (^)(WKPermissionDecision))decisionHandler API_AVAILABLE(ios(15.0)) {
  decisionHandler(WKPermissionDecisionDeny);
}
- (void)webView:(WKWebView *)view decidePolicyForNavigationResponse:(WKNavigationResponse *)response
    decisionHandler:(void (^)(WKNavigationResponsePolicy))finish {
  auto *w = self.w;
  bool allow = known(w) && response.isForMainFrame &&
               g_cb.on_navigate(g_cb.ctx, w, response.response.URL.absoluteString.UTF8String);
  finish(allow ? WKNavigationResponsePolicyAllow : WKNavigationResponsePolicyCancel);
}
@end

static TureenSchemeHandler *g_scheme_handler;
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
  g_cb = *cb;
  g_inited = true;
  return TUREEN_OK;
}

int tureen_pal_run(void) { return tureen_ios_application_main(); }

void tureen_pal_quit(int) {
  // UIKit does not expose a programmatic process exit.
  if (g_stopped.exchange(true)) return;
  while (!g_windows.empty()) tureen_pal_window_close(*g_windows.begin());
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
  // Desktop window chrome has no meaning for one full-screen scene.
  if (d->title_bar_style != TUREEN_TITLE_BAR_VISIBLE || d->hidden_title || d->theme != TUREEN_THEME_SYSTEM ||
      d->min_width > 0 || d->min_height > 0 || (d->background_color && *d->background_color) ||
      d->has_traffic_light_position)
    return TUREEN_UNSUPPORTED;
  if (!g_windows.empty() || !tureen_ios_scene()) return TUREEN_UNSUPPORTED;
  NSURL *url = [NSURL URLWithString:[NSString stringWithUTF8String:d->url]];
  if (!url) return TUREEN_INVALID_ARGUMENT;
  auto *w = new tureen_window{};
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
  w->win = [[UIWindow alloc] initWithWindowScene:tureen_ios_scene()];
  w->view = [[WKWebView alloc] initWithFrame:w->win.bounds configuration:cfg];
  if (@available(iOS 16.4, *)) w->view.inspectable = d->devtools;
  w->view.navigationDelegate = del;
  w->view.UIDelegate = del;
  UIViewController *controller = [UIViewController new];
  controller.view = w->view;
  w->win.rootViewController = controller;
  [w->win makeKeyAndVisible];
  g_windows.insert(w);
  // Load from the main loop so the core registers the window first.
  dispatch_async(dispatch_get_main_queue(), ^{
    if (known(w)) [w->view loadRequest:[NSURLRequest requestWithURL:url]];
  });
  *out = w;
  return TUREEN_OK;
}

tureen_status tureen_pal_window_close(tureen_window *w) {
  if (!known(w)) return TUREEN_INVALID_ARGUMENT;
  w->closing = true;
  g_windows.erase(w);  // on_close may synchronously quit the runtime.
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
  w->delegate.w = nullptr;
  w->win.hidden = YES;
  w->win.rootViewController = nil;
  delete w;
  return TUREEN_OK;
}

tureen_status tureen_pal_window_set_title(tureen_window *, const char *) { return TUREEN_UNSUPPORTED; }
tureen_status tureen_pal_window_set_size(tureen_window *, int, int) { return TUREEN_UNSUPPORTED; }
tureen_status tureen_pal_window_set_theme(tureen_window *, int) { return TUREEN_UNSUPPORTED; }
tureen_status tureen_pal_window_focus(tureen_window *) { return TUREEN_UNSUPPORTED; }
// One full-screen WebView: it cannot be hidden (window.show and window.hide
// are desktop operations).
tureen_status tureen_pal_window_set_visible(tureen_window *, int) { return TUREEN_UNSUPPORTED; }

// Window chrome and state (P5a) are desktop features. One full-screen scene
// has no position, minimize or maximize to change.
tureen_status tureen_pal_window_get_position(tureen_window *, int *, int *) { return TUREEN_UNSUPPORTED; }
tureen_status tureen_pal_window_set_position(tureen_window *, int, int) { return TUREEN_UNSUPPORTED; }
// Window dragging (P5b) has no native title bar on iOS.
tureen_status tureen_pal_window_start_drag(tureen_window *) { return TUREEN_UNSUPPORTED; }
tureen_status tureen_pal_window_set_maximized(tureen_window *, int) { return TUREEN_UNSUPPORTED; }
tureen_status tureen_pal_window_get_maximized(tureen_window *, int *) { return TUREEN_UNSUPPORTED; }
tureen_status tureen_pal_window_get_fullscreen(tureen_window *, int *) { return TUREEN_UNSUPPORTED; }
tureen_status tureen_pal_window_get_decorations(tureen_window *, int *decorations) {
  if (decorations) *decorations = 0;
  return TUREEN_OK;
}
tureen_status tureen_pal_screen_work_area(int, int, int, int, int *, int *, int *, int *) {
  return TUREEN_UNSUPPORTED;
}

tureen_status tureen_pal_window_get_size(tureen_window *w, int *width, int *height) {
  if (!known(w) || !width || !height) return TUREEN_INVALID_ARGUMENT;
  *width = static_cast<int>(w->view.bounds.size.width);
  *height = static_cast<int>(w->view.bounds.size.height);
  return TUREEN_OK;
}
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

void tureen_ios_attach(UIWindowScene *scene) {
  for (auto *w : g_windows) {
    w->win.windowScene = scene;
    if (scene) [w->win makeKeyAndVisible];
  }
}
