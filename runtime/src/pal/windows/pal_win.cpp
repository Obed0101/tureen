// Windows PAL: Win32 + WebView2 (COM, no WRL, so MSVC and mingw-w64 both work).
//  - app origin:      https://tureen.localhost/ served from WebResourceRequested
//                     (no socket); reported to the core as tureen://app/
//  - message channel: postMessage("<n>:<json>") / PostWebMessageAsString,
//                     correlated by n in bridge.js (WebView2 has no reply API)
//  - byte channel:    fetch() to the app origin; bodies via get_Content
// The loader comes from WebView2Loader.dll, or is linked statically with
// TUREEN_WV2_STATIC (WebView2LoaderStatic.lib, MSVC ABI only).
#include <windows.h>
#include <objbase.h>
#include <shlwapi.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cwchar>
#include <functional>
#include <limits>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "WebView2.h"
#include "../../safety/opaque_ops.h"
#include "pal_win_internal.h"
#include "pal_win_safety.h"
#include "tureen/pal.h"
#include "../post_main.h"

namespace {

constexpr char kAppPrefix[] = "tureen://app/";
constexpr UINT WM_TUREEN_POST = WM_APP + 1;

std::wstring widen(const char *s, size_t n) {
  if (!n) return {};
  int len = MultiByteToWideChar(CP_UTF8, 0, s, static_cast<int>(n), nullptr, 0);
  std::wstring w(static_cast<size_t>(len), L'\0');
  MultiByteToWideChar(CP_UTF8, 0, s, static_cast<int>(n), &w[0], len);
  return w;
}
std::wstring widen(const std::string &s) { return widen(s.data(), s.size()); }
std::string narrow(const wchar_t *w) {
  if (!w || !*w) return {};
  int len = WideCharToMultiByte(CP_UTF8, 0, w, -1, nullptr, 0, nullptr, nullptr);
  std::string s(static_cast<size_t>(len > 0 ? len - 1 : 0), '\0');
  if (len > 1) WideCharToMultiByte(CP_UTF8, 0, w, -1, &s[0], len, nullptr, nullptr);
  return s;
}
// https://tureen.localhost/x -> tureen://app/x (other URLs unchanged)
std::string to_app_url(const std::string &u) {
  const std::string host = "https://tureen.localhost/";
  if (u.compare(0, host.size(), host) == 0) return kAppPrefix + u.substr(host.size());
  return u;
}
std::string to_host_url(const std::string &u) {
  const std::string app = kAppPrefix;
  if (u.compare(0, app.size(), app) == 0) return "https://tureen.localhost/" + u.substr(app.size());
  return u;
}

// Minimal COM callback object: one Invoke signature, reference counted.
// QueryInterface answers for any IID because WebView2 only asks a handler
// for its own interface or IUnknown (the interface IIDs live in a GUID
// library that mingw-w64 does not ship).
template <class I, class... A>
class Callback final : public I {
 public:
  explicit Callback(std::function<HRESULT(A...)> fn) : fn_(std::move(fn)) {}
  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID, void **out) override {
    *out = this;
    AddRef();
    return S_OK;
  }
  ULONG STDMETHODCALLTYPE AddRef() override { return ++ref_; }
  ULONG STDMETHODCALLTYPE Release() override {
    ULONG r = --ref_;
    if (!r) delete this;
    return r;
  }
  HRESULT STDMETHODCALLTYPE Invoke(A... a) override { return fn_(a...); }

 private:
  std::function<HRESULT(A...)> fn_;
  std::atomic<ULONG> ref_{1};
};
template <class I, class... A, class F>
auto make_cb(F fn) {
  // The temporary owns the initial reference through the registration call.
  // WebView2 retains its own reference only when it needs the handler later.
  auto cb = std::make_unique<Callback<I, A...>>(std::function<HRESULT(A...)>(std::move(fn)));
  return tureen::pal_win::initial_ref<I>(std::move(cb));
}

template <class T>
void release(T *&p) {
  if (p) p->Release();
  p = nullptr;
}

}  // namespace

struct tureen_reply {
  tureen::safety::Handle<tureen_window> window;
  std::string n;
};

struct tureen_scheme_request {
  tureen::safety::Handle<tureen_window> window;
  ICoreWebView2WebResourceRequestedEventArgs *args = nullptr;
  ICoreWebView2Deferral *deferral = nullptr;
  ICoreWebView2HttpRequestHeaders *headers = nullptr;
  std::map<std::string, std::string> header_cache;  // names lower-cased
  std::string url, method, body;
  bool body_read = false, body_ok = true;
  ~tureen_scheme_request() {
    if (deferral) deferral->Complete();
    release(deferral);
    release(headers);
    release(args);
  }
};

namespace {

tureen::safety::OpaqueOps<tureen_reply> g_replies;
tureen::safety::OpaqueOps<tureen_scheme_request> g_requests;
tureen_pal_callbacks g_cb{};
bool g_inited = false;
std::atomic<bool> g_stopped{false};
std::atomic<HWND> g_msg_hwnd{nullptr};
ICoreWebView2Environment *g_env = nullptr;
bool g_env_failed = false;
// Owns every window. GWLP_USERDATA and the WebView2 callbacks that may run
// after the window is gone hold a handle into it, not a pointer.
tureen::safety::HandleTable<tureen_window> g_window_table;
std::set<tureen_window *> g_windows;      // pointers handed to the core, for known()
std::set<tureen_window *> g_waiting_env;  // created before the environment was ready
// Calls for the main thread; WM_TUREEN_POST carries only their id.
tureen::pal_win::PostQueue g_posted;
std::map<UINT_PTR, std::pair<tureen_main_fn, void *>> g_timers;
UINT_PTR g_next_timer = 1;
int g_exit_code = 0;

bool known(tureen_window *w) { return w && g_windows.count(w) && !w->closing; }

// The live window behind a handle, or nullptr if it was destroyed or closes.
tureen_window *live(tureen::safety::Handle<tureen_window> h) {
  tureen_window *w = g_window_table.resolve(h);
  return w && !w->closing ? w : nullptr;
}

// The window of a TureenWindow HWND, from the handle in GWLP_USERDATA. Any
// other window (another class, or a value left by a destroyed window) gives
// nullptr.
tureen_window *window_of(HWND h) {
  if (!h) return nullptr;
  auto handle = tureen::pal_win::from_userdata<tureen_window>(static_cast<std::int64_t>(GetWindowLongPtrW(h, GWLP_USERDATA)));
  tureen_window *w = g_window_table.resolve(handle);
  return w && w->hwnd == h ? w : nullptr;
}

// Queues `call` for the main thread. On failure the call is taken back and
// destroyed without running, so the caller may free what it uses.
bool post_call(std::function<void()> call) {
  HWND h = g_msg_hwnd;
  if (g_stopped || !h || !call) return false;
  std::uint64_t id = g_posted.push(std::move(call));
  if (!id) return false;
  if (PostMessageW(h, WM_TUREEN_POST, static_cast<WPARAM>(id), 0)) return true;
  g_posted.take(id);
  return false;
}

void add_policy_handlers(tureen_window *w) {
  EventRegistrationToken tok;
  auto nav = [self = w->self](ICoreWebView2 *, ICoreWebView2NavigationStartingEventArgs *a) -> HRESULT {
    auto *w = live(self);
    if (!w) { a->put_Cancel(TRUE); return S_OK; }
    LPWSTR uri = nullptr;
    a->get_Uri(&uri);
    std::string u = to_app_url(narrow(uri));
    CoTaskMemFree(uri);
    if (w->closing || !g_cb.on_navigate(g_cb.ctx, w, u.c_str())) a->put_Cancel(TRUE);
    return S_OK;
  };
  w->wv->add_NavigationStarting(
      make_cb<ICoreWebView2NavigationStartingEventHandler, ICoreWebView2 *, ICoreWebView2NavigationStartingEventArgs *>(
          nav).get(),
      &tok);
  w->wv->add_FrameNavigationStarting(
      make_cb<ICoreWebView2NavigationStartingEventHandler, ICoreWebView2 *, ICoreWebView2NavigationStartingEventArgs *>(
          nav).get(),
      &tok);
  w->wv->add_NewWindowRequested(
      make_cb<ICoreWebView2NewWindowRequestedEventHandler, ICoreWebView2 *, ICoreWebView2NewWindowRequestedEventArgs *>(
          [](ICoreWebView2 *, ICoreWebView2NewWindowRequestedEventArgs *a) -> HRESULT {
            a->put_Handled(TRUE);  // no popups in Phase 2
            return S_OK;
          }).get(),
      &tok);
  w->wv->add_PermissionRequested(
      make_cb<ICoreWebView2PermissionRequestedEventHandler, ICoreWebView2 *,
              ICoreWebView2PermissionRequestedEventArgs *>(
          [](ICoreWebView2 *, ICoreWebView2PermissionRequestedEventArgs *a) -> HRESULT {
            a->put_State(COREWEBVIEW2_PERMISSION_STATE_DENY);
            return S_OK;
          }).get(),
      &tok);
  // Load failures and renderer crashes leave a blank window with no page
  // to report them, so say so on stderr.
  w->wv->add_NavigationCompleted(
      make_cb<ICoreWebView2NavigationCompletedEventHandler, ICoreWebView2 *,
              ICoreWebView2NavigationCompletedEventArgs *>(
          [self = w->self](ICoreWebView2 *, ICoreWebView2NavigationCompletedEventArgs *a) -> HRESULT {
            auto *w = live(self);
            if (!w) return S_OK;
            BOOL ok = TRUE;
            COREWEBVIEW2_WEB_ERROR_STATUS st = COREWEBVIEW2_WEB_ERROR_STATUS_UNKNOWN;
            a->get_IsSuccess(&ok);
            a->get_WebErrorStatus(&st);
            // Cancelled navigations are the navigation policy at work.
            if (!ok && st != COREWEBVIEW2_WEB_ERROR_STATUS_OPERATION_CANCELED)
              std::fprintf(stderr, "tureen: WebView2 navigation failed (web error status %d)\n", static_cast<int>(st));
            // Update trial: the first main-document load must succeed with a
            // 2xx response from the app origin.
            if (auto callback = w->initial_load) {
              w->initial_load = nullptr;
              int status = ok ? 200 : 0;
              ICoreWebView2NavigationCompletedEventArgs2 *a2 = nullptr;
              if (SUCCEEDED(a->QueryInterface(IID_ICoreWebView2NavigationCompletedEventArgs2,
                                              reinterpret_cast<void **>(&a2))) && a2) {
                a2->get_HttpStatusCode(&status);
                a2->Release();
              }
              LPWSTR src = nullptr;
              std::string url;
              if (SUCCEEDED(w->wv->get_Source(&src)) && src) url = to_app_url(narrow(src));
              CoTaskMemFree(src);
              if (!w->closing) callback(ok && status >= 200 && status < 300 && url.rfind(kAppPrefix, 0) == 0);
            }
            return S_OK;
          }).get(),
      &tok);
  w->wv->add_ProcessFailed(
      make_cb<ICoreWebView2ProcessFailedEventHandler, ICoreWebView2 *, ICoreWebView2ProcessFailedEventArgs *>(
          [](ICoreWebView2 *, ICoreWebView2ProcessFailedEventArgs *a) -> HRESULT {
            COREWEBVIEW2_PROCESS_FAILED_KIND kind = COREWEBVIEW2_PROCESS_FAILED_KIND_BROWSER_PROCESS_EXITED;
            a->get_ProcessFailedKind(&kind);
            std::fprintf(stderr, "tureen: WebView2 process failed (kind %d)\n", static_cast<int>(kind));
            return S_OK;
          }).get(),
      &tok);
  w->wv->add_ContentLoading(
      make_cb<ICoreWebView2ContentLoadingEventHandler, ICoreWebView2 *, ICoreWebView2ContentLoadingEventArgs *>(
          [self = w->self](ICoreWebView2 *, ICoreWebView2ContentLoadingEventArgs *) -> HRESULT {
            auto *w = live(self);
            if (!w) return S_OK;
            if (!w->closing) g_cb.on_document(g_cb.ctx, w);
            return S_OK;
          }).get(),
      &tok);
}

std::string origin_of(std::string url) {
  size_t slash = url.find('/', url.find("://") == std::string::npos ? 0 : url.find("://") + 3);
  if (slash != std::string::npos) url.resize(slash);
  return url;
}

void add_channel_handlers(tureen_window *w) {
  EventRegistrationToken tok;
  w->wv->add_WebMessageReceived(
      make_cb<ICoreWebView2WebMessageReceivedEventHandler, ICoreWebView2 *,
              ICoreWebView2WebMessageReceivedEventArgs *>(
          [self = w->self](ICoreWebView2 *, ICoreWebView2WebMessageReceivedEventArgs *a) -> HRESULT {
            auto *w = live(self);
            if (!w) return S_OK;
            if (w->closing) return S_OK;
            LPWSTR src = nullptr, msg = nullptr;
            a->get_Source(&src);
            std::string origin = origin_of(to_app_url(narrow(src)));
            CoTaskMemFree(src);
            if (FAILED(a->TryGetWebMessageAsString(&msg)) || !msg) return S_OK;
            bool drop = std::wcscmp(msg, kTureenDropMessage) == 0;
            std::string text = narrow(msg);
            CoTaskMemFree(msg);
            if (drop) {
              // Only the app's own pages (or its dev server) deliver drops.
              if (origin == "tureen://app" || origin == origin_of(to_app_url(w->url))) tureen_win_drop(w, a);
              return S_OK;
            }
            if (text.rfind("tureen-drag:", 0) == 0) {
              // Same-origin check as drops; the phases grant nothing.
              if (origin == "tureen://app" || origin == origin_of(to_app_url(w->url))) tureen_win_drag(w, text);
              return S_OK;
            }
            size_t colon = text.find(':');
            if (colon == std::string::npos || colon == 0 || colon > 16) return S_OK;
            auto *r = g_replies.start(std::make_unique<tureen_reply>(tureen_reply{self, text.substr(0, colon)}));
            if (!r) return E_OUTOFMEMORY;
            w->replies.insert(r);
            g_cb.on_message(g_cb.ctx, w, origin.c_str(), reinterpret_cast<const uint8_t *>(text.data() + colon + 1),
                            text.size() - colon - 1, r);
            return S_OK;
          }).get(),
      &tok);
  w->wv->AddWebResourceRequestedFilter(L"https://tureen.localhost/*", COREWEBVIEW2_WEB_RESOURCE_CONTEXT_ALL);
  w->wv->add_WebResourceRequested(
      make_cb<ICoreWebView2WebResourceRequestedEventHandler, ICoreWebView2 *,
              ICoreWebView2WebResourceRequestedEventArgs *>(
          [self = w->self](ICoreWebView2 *, ICoreWebView2WebResourceRequestedEventArgs *a) -> HRESULT {
            auto *w = live(self);
            if (!w) return S_OK;
            if (w->closing) return S_OK;
            ICoreWebView2WebResourceRequest *req = nullptr;
            if (FAILED(a->get_Request(&req)) || !req) return S_OK;
            auto r = std::make_unique<tureen_scheme_request>();
            r->window = self;
            LPWSTR uri = nullptr, method = nullptr;
            req->get_Uri(&uri);
            req->get_Method(&method);
            r->url = to_app_url(narrow(uri));
            r->method = method ? narrow(method) : "GET";
            CoTaskMemFree(uri);
            CoTaskMemFree(method);
            req->get_Headers(&r->headers);
            IStream *body = nullptr;
            if (SUCCEEDED(req->get_Content(&body)) && body) {
              char buf[65536];
              ULONG got = 0;
              HRESULT hr;
              while ((hr = body->Read(buf, sizeof buf, &got)) == S_OK || (hr == S_FALSE && got)) {
                r->body.append(buf, got);
                if (r->body.size() > (256u << 20)) break;
                if (hr == S_FALSE) break;
              }
              if (FAILED(hr)) r->body_ok = false;
              body->Release();
            }
            req->Release();
            r->args = a;
            a->AddRef();
            a->GetDeferral(&r->deferral);
            r->body_read = true;
            w = live(self);
            if (!w) return S_OK;
            auto *token = g_requests.start(std::move(r));
            if (!token) return E_OUTOFMEMORY;
            w->requests.insert(token);
            g_cb.on_scheme(g_cb.ctx, w, token);
            return S_OK;
          }).get(),
      &tok);
}

// On the hosted runner WebView2 blocked frames and remote fetches by the
// CSP but still ran eval and new Function under script-src 'self'. Until
// the cause is known, this script runs before any page script and removes
// the usual ways to turn strings into code. It narrows the gap; it is not
// a guarantee like engine-level CSP enforcement.
const wchar_t kNoStringCode[] = LR"js((() => {
  "use strict";
  const no = () => { throw new EvalError("code from strings is blocked by the Content-Security-Policy"); };
  const fix = (o, k, v) => Object.defineProperty(o, k, { value: v, writable: false, configurable: false });
  const ctors = [Function, (async function () {}).constructor, (function* () {}).constructor,
                 (async function* () {}).constructor];
  for (const C of ctors) {
    const G = function () { return no(); };
    G.prototype = C.prototype;
    fix(C.prototype, "constructor", G);
    if (C === Function) fix(window, "Function", G);
  }
  fix(window, "eval", no);
  for (const k of ["setTimeout", "setInterval"]) {
    const orig = window[k];
    fix(window, k, function (fn, ...rest) {
      if (typeof fn !== "function") no();
      return orig.call(window, fn, ...rest);
    });
  }
})();)js";

void create_controller(tureen_window *target) {
  g_env->CreateCoreWebView2Controller(
      target->hwnd,
      make_cb<ICoreWebView2CreateCoreWebView2ControllerCompletedHandler, HRESULT, ICoreWebView2Controller *>(
          [self = target->self](HRESULT hr, ICoreWebView2Controller *ctrl) -> HRESULT {
            // The window may be gone (and its memory reused) by now.
            tureen_window *w = live(self);
            if (!w) return S_OK;
            if (FAILED(hr) || !ctrl) {
              std::fprintf(stderr, "tureen: WebView2 controller failed (0x%08lx)\n", static_cast<unsigned long>(hr));
              DestroyWindow(w->hwnd);
              return S_OK;
            }
            w->ctrl = ctrl;
            ctrl->AddRef();
            ctrl->get_CoreWebView2(&w->wv);
            if (w->has_background) {
              // The page background before the document paints. Older
              // WebView2 runtimes lack the controller2 interface.
              ICoreWebView2Controller2 *ctrl2 = nullptr;
              // The IID constant works for MSVC and mingw-w64; IID_PPV_ARGS
              // needs a __uuidof specialization that mingw-w64 lacks.
              if (SUCCEEDED(ctrl->QueryInterface(IID_ICoreWebView2Controller2,
                                                 reinterpret_cast<void **>(&ctrl2))) &&
                  ctrl2) {
                ctrl2->put_DefaultBackgroundColor(w->background);
                ctrl2->Release();
              } else {
                std::fprintf(stderr, "tureen: cannot apply the requested window background\n");
              }
            }
            RECT rc;
            GetClientRect(w->hwnd, &rc);
            ctrl->put_Bounds(rc);
            ICoreWebView2Settings *s = nullptr;
            BOOL inspector = TRUE;
            if (FAILED(w->wv->get_Settings(&s)) || !s ||
                FAILED(s->put_AreDevToolsEnabled(w->devtools ? TRUE : FALSE)) ||
                FAILED(s->get_AreDevToolsEnabled(&inspector)) || (!!inspector != w->devtools)) {
              if (s) s->Release();
              std::fprintf(stderr, "tureen: cannot enforce WebView inspection setting\n");
              DestroyWindow(w->hwnd);
              return S_OK;
            }
            s->put_AreHostObjectsAllowed(FALSE);
            s->put_IsStatusBarEnabled(FALSE);
            s->put_IsWebMessageEnabled(TRUE);
            s->Release();
            w->wv->AddScriptToExecuteOnDocumentCreated(kNoStringCode, nullptr);
            w->wv->AddScriptToExecuteOnDocumentCreated(kTureenDropScript, nullptr);
            EventRegistrationToken tok;
            ctrl->add_AcceleratorKeyPressed(
                make_cb<ICoreWebView2AcceleratorKeyPressedEventHandler, ICoreWebView2Controller *,
                        ICoreWebView2AcceleratorKeyPressedEventArgs *>(
                    [self](ICoreWebView2Controller *, ICoreWebView2AcceleratorKeyPressedEventArgs *a) -> HRESULT {
                      tureen_window *w = live(self);
                      COREWEBVIEW2_KEY_EVENT_KIND kind = COREWEBVIEW2_KEY_EVENT_KIND_KEY_UP;
                      UINT vk = 0;
                      a->get_KeyEventKind(&kind);
                      a->get_VirtualKey(&vk);
                      bool sys = kind == COREWEBVIEW2_KEY_EVENT_KIND_SYSTEM_KEY_DOWN;
                      if ((kind == COREWEBVIEW2_KEY_EVENT_KIND_KEY_DOWN || sys) && w && tureen_win_key(w, vk, sys, true))
                        a->put_Handled(TRUE);
                      return S_OK;
                    }).get(),
                &tok);
            if (!w->init_js.empty()) w->wv->AddScriptToExecuteOnDocumentCreated(widen(w->init_js).c_str(), nullptr);
            add_policy_handlers(w);
            add_channel_handlers(w);
            w->wv->Navigate(widen(to_host_url(w->url)).c_str());
            return S_OK;
          }).get());
}

// WebView2 (hosted Windows runner, December 2026) differs from WebKit for
// responses made in WebResourceRequested:
// - with Cross-Origin-Opener-Policy or Cross-Origin-Embedder-Policy the
//   document loses window.chrome.webview and the scripts added with
//   AddScriptToExecuteOnDocumentCreated, so the bridge never starts. Both
//   headers are dropped; pages are not cross-origin isolated on Windows.
// - the policy is also delivered in a <meta> element at the start of
//   <head>, so it holds even if the header of an intercepted response is
//   not applied. frame-ancestors, report-uri and sandbox are not valid in
//   <meta>; the navigation policy covers frames.
// - the policy blocks frames and remote fetches, but eval and new Function
//   still run under script-src 'self' (cause unknown; see runtime/RESULTS.md);
//   kNoStringCode covers that.
bool starts_with_ci(const std::string &s, const char *prefix) {
  size_t n = std::strlen(prefix);
  if (s.size() < n) return false;
  for (size_t i = 0; i < n; i++)
    if (std::tolower(static_cast<unsigned char>(s[i])) != std::tolower(static_cast<unsigned char>(prefix[i])))
      return false;
  return true;
}

bool skip_header(const std::string &line) {
  return starts_with_ci(line, "Cross-Origin-Opener-Policy:") || starts_with_ci(line, "Cross-Origin-Embedder-Policy:");
}

bool inject_csp_meta(std::string &html, std::string csp) {
  std::string kept;
  for (size_t i = 0; i <= csp.size();) {
    size_t semi = csp.find(';', i);
    if (semi == std::string::npos) semi = csp.size();
    std::string d = csp.substr(i, semi - i);
    size_t b = d.find_first_not_of(' ');
    d = b == std::string::npos ? std::string() : d.substr(b);
    if (!d.empty() && !starts_with_ci(d, "frame-ancestors") && !starts_with_ci(d, "report-uri") &&
        !starts_with_ci(d, "sandbox"))
      kept += (kept.empty() ? "" : "; ") + d;
    i = semi + 1;
  }
  if (kept.empty()) return false;
  std::string attr;
  for (char c : kept) {
    if (c == '&') attr += "&amp;";
    else if (c == '"') attr += "&quot;";
    else if (c == '<') attr += "&lt;";
    else attr += c;
  }
  std::string meta = "<meta http-equiv=\"Content-Security-Policy\" content=\"" + attr + "\">";
  // After the doctype and inside <head>: a <meta> before the doctype would
  // switch the page to quirks mode.
  std::string lower(html.size(), '\0');
  for (size_t i = 0; i < html.size(); i++) lower[i] = static_cast<char>(std::tolower(static_cast<unsigned char>(html[i])));
  size_t at = std::string::npos;
  size_t head = lower.find("<head");
  if (head != std::string::npos && (head + 5 == lower.size() || lower[head + 5] == '>' || std::isspace(static_cast<unsigned char>(lower[head + 5]))))
    at = lower.find('>', head);
  if (at == std::string::npos) {
    size_t doc = lower.find("<!doctype");
    at = doc == std::string::npos ? std::string::npos : lower.find('>', doc);
  }
  html.insert(at == std::string::npos ? 0 : at + 1, meta);
  return true;
}

LRESULT CALLBACK msg_proc(HWND h, UINT m, WPARAM wp, LPARAM lp) {
  if (m == WM_TUREEN_POST) {
    // wp is the id of a queued call; an unknown id (taken back) does nothing.
    if (std::function<void()> call = g_posted.take(static_cast<std::uint64_t>(wp))) call();
    return 0;
  }
  if (m == WM_TIMER) {
    KillTimer(h, wp);
    auto it = g_timers.find(wp);
    if (it == g_timers.end()) return 0;
    auto t = it->second;
    g_timers.erase(it);
    t.first(t.second);
    return 0;
  }
  return DefWindowProcW(h, m, wp, lp);
}

void geometry_changed(tureen_window *w) {
  if (w && g_windows.count(w) && g_cb.on_window_geometry) g_cb.on_window_geometry(g_cb.ctx, w);
}

// Geometry getters also work while the window is destroyed: the core saves
// the final state from WM_DESTROY, before the struct is deleted.
bool present(tureen_window *w) { return w && g_windows.count(w) && w->hwnd; }

LRESULT CALLBACK win_proc(HWND h, UINT m, WPARAM wp, LPARAM lp) {
  tureen_window *w = window_of(h);
  switch (m) {
    case WM_GETMINMAXINFO: {
      if (!w || (w->min_w <= 0 && w->min_h <= 0)) break;
      DefWindowProcW(h, m, wp, lp);
      auto *mmi = reinterpret_cast<MINMAXINFO *>(lp);
      UINT dpi = GetDpiForWindow(h);
      if (!dpi) return 0;
      RECT r{0, 0, MulDiv(w->min_w, static_cast<int>(dpi), 96), MulDiv(w->min_h, static_cast<int>(dpi), 96)};
      DWORD style = static_cast<DWORD>(GetWindowLongPtrW(h, GWL_STYLE));
      DWORD ex = static_cast<DWORD>(GetWindowLongPtrW(h, GWL_EXSTYLE));
      AdjustWindowRectExForDpi(&r, style, FALSE, ex, dpi);
      if (w->min_w > 0) mmi->ptMinTrackSize.x = std::max<LONG>(mmi->ptMinTrackSize.x, r.right - r.left);
      if (w->min_h > 0) mmi->ptMinTrackSize.y = std::max<LONG>(mmi->ptMinTrackSize.y, r.bottom - r.top);
      return 0;
    }
    case WM_SIZE:
      if (w && w->ctrl) {
        RECT rc;
        GetClientRect(h, &rc);
        w->ctrl->put_Bounds(rc);
      }
      if (w) geometry_changed(w);
      return 0;
    case WM_MOVE:
      if (w) geometry_changed(w);
      return 0;
    case WM_COMMAND:
      if (w && known(w) && HIWORD(wp) == 0 && !lp && tureen_win_menu_command(w, LOWORD(wp))) return 0;
      break;
    case WM_CLOSE:
      // The native close button, Alt+F4 and the system menu. The core may
      // veto; DestroyWindow is the runtime-decided close and skips WM_CLOSE.
      if (!w || !known(w)) break;
      if (g_cb.on_close_request && !g_cb.on_close_request(g_cb.ctx, w)) return 0;
      DestroyWindow(h);
      return 0;
    case WM_DESTROY:
      if (w) {
        tureen_win_window_closing(w);
        w->closing = true;
        g_cb.on_close(g_cb.ctx, w);
        tureen_win_window_destroyed(w);
        for (auto *r : w->replies) g_replies.take(r);
        for (auto *r : w->requests) g_requests.take(r);
        if (w->ctrl) w->ctrl->Close();
        release(w->wv);
        release(w->ctrl);
        g_windows.erase(w);
        g_waiting_env.erase(w);
        SetWindowLongPtrW(h, GWLP_USERDATA, 0);
        g_window_table.destroy(w->self);  // deletes w; its handle is stale from here
      }
      return 0;
  }
  return DefWindowProcW(h, m, wp, lp);
}

bool parse_color(const char *text, COREWEBVIEW2_COLOR *out) {
  if (!text || text[0] != '#') return false;
  size_t n = std::strlen(text);
  if (n != 7 && n != 9) return false;
  unsigned int v[4] = {0, 0, 0, 255};
  for (size_t i = 1; i < n; i += 2) {
    unsigned int x = 0;
    for (size_t j = 0; j < 2; j++) {
      char c = text[i + j];
      int d = c >= '0' && c <= '9' ? c - '0'
              : c >= 'a' && c <= 'f' ? c - 'a' + 10
              : c >= 'A' && c <= 'F' ? c - 'A' + 10
                                     : -1;
      if (d < 0) return false;
      x = x * 16 + static_cast<unsigned int>(d);
    }
    v[(i - 1) / 2] = x;
  }
  out->A = static_cast<BYTE>(v[3]);
  out->R = static_cast<BYTE>(v[0]);
  out->G = static_cast<BYTE>(v[1]);
  out->B = static_cast<BYTE>(v[2]);
  return true;
}

// Work area in logical pixels. Windows reports monitor rectangles in physical
// pixels; the system DPI is the approximation for a per-monitor layout.
bool monitor_work_area_logical(int x, int y, int width, int height, int *ax, int *ay, int *aw, int *ah) {
  UINT dpi = GetDpiForSystem();
  RECT want{MulDiv(x, static_cast<int>(dpi), 96), MulDiv(y, static_cast<int>(dpi), 96),
            MulDiv(x + width, static_cast<int>(dpi), 96), MulDiv(y + height, static_cast<int>(dpi), 96)};
  HMONITOR monitor = MonitorFromRect(&want, MONITOR_DEFAULTTONEAREST);
  MONITORINFO info{};
  info.cbSize = sizeof info;
  if (!monitor || !GetMonitorInfoW(monitor, &info)) return false;
  *ax = MulDiv(info.rcWork.left, 96, static_cast<int>(dpi));
  *ay = MulDiv(info.rcWork.top, 96, static_cast<int>(dpi));
  *aw = MulDiv(info.rcWork.right - info.rcWork.left, 96, static_cast<int>(dpi));
  *ah = MulDiv(info.rcWork.bottom - info.rcWork.top, 96, static_cast<int>(dpi));
  return true;
}

}  // namespace

std::wstring tureen_win_widen(const char *s, size_t n) { return widen(s, n); }
std::wstring tureen_win_widen(const std::string &s) { return widen(s); }
std::string tureen_win_narrow(const wchar_t *w) { return narrow(w); }
bool tureen_win_known(tureen_window *w) { return known(w); }

int tureen_win_request_quit(void) {
  if (!g_cb.on_quit_request) {
    tureen_pal_quit(0);
    return 1;
  }
  return g_cb.on_quit_request(g_cb.ctx);
}
bool tureen_win_post(std::function<void()> fn) { return post_call(std::move(fn)); }
bool tureen::pal::post_owned(std::function<void()> fn) { return post_call(std::move(fn)); }

namespace {

using CreateEnvFn = HRESULT(STDAPICALLTYPE *)(PCWSTR, PCWSTR, ICoreWebView2EnvironmentOptions *,
                                               ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler *);

}  // namespace

extern "C" {

tureen_status tureen_pal_init(const tureen_pal_callbacks *cb) {
  if (!cb || !cb->on_message || !cb->on_scheme || !cb->on_navigate || !cb->on_close || !cb->on_document)
    return TUREEN_INVALID_ARGUMENT;
  if (g_inited) return TUREEN_ERROR;
  if (FAILED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED))) return TUREEN_ERROR;
  SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
  HINSTANCE inst = GetModuleHandleW(nullptr);
  WNDCLASSW mc{};
  mc.lpfnWndProc = msg_proc;
  mc.hInstance = inst;
  mc.lpszClassName = L"TureenMessages";
  RegisterClassW(&mc);
  g_msg_hwnd = CreateWindowExW(0, L"TureenMessages", L"", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, inst, nullptr);
  WNDCLASSW wc{};
  wc.lpfnWndProc = win_proc;
  wc.hInstance = inst;
  wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
  wc.lpszClassName = L"TureenWindow";
  RegisterClassW(&wc);
  if (!g_msg_hwnd) return TUREEN_ERROR;
  tureen_win_modules_init(inst);
  g_cb = *cb;
  g_inited = true;

#ifdef TUREEN_WV2_STATIC
  CreateEnvFn create = &CreateCoreWebView2EnvironmentWithOptions;
#else
  HMODULE loader = LoadLibraryW(L"WebView2Loader.dll");
  CreateEnvFn create =
      loader ? reinterpret_cast<CreateEnvFn>(
                   reinterpret_cast<void *>(GetProcAddress(loader, "CreateCoreWebView2EnvironmentWithOptions")))
             : nullptr;
#endif
  if (!create) return TUREEN_UNSUPPORTED;
  HRESULT hr = create(
      nullptr, nullptr, nullptr,
      make_cb<ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler, HRESULT, ICoreWebView2Environment *>(
          [](HRESULT hr, ICoreWebView2Environment *env) -> HRESULT {
            if (FAILED(hr) || !env) {
              std::fprintf(stderr, "tureen: WebView2 runtime unavailable (0x%08lx)\n", static_cast<unsigned long>(hr));
              g_env_failed = true;
              // By handle: destroying one window erases it from g_waiting_env.
              std::vector<tureen::safety::Handle<tureen_window>> waiting;
              for (auto *w : g_waiting_env) waiting.push_back(w->self);
              for (auto h : waiting)
                if (tureen_window *w = g_window_table.resolve(h)) DestroyWindow(w->hwnd);
              return S_OK;
            }
            g_env = env;
            env->AddRef();
            std::vector<tureen::safety::Handle<tureen_window>> waiting;
            for (auto *w : g_waiting_env) waiting.push_back(w->self);
            g_waiting_env.clear();
            for (auto h : waiting)
              if (tureen_window *w = live(h)) create_controller(w);
            return S_OK;
          }).get());
  return FAILED(hr) ? TUREEN_UNSUPPORTED : TUREEN_OK;
}

int tureen_pal_run(void) {
  if (!g_inited) return 1;
  MSG msg;
  while (!g_stopped && GetMessageW(&msg, nullptr, 0, 0) > 0) {
    // Menu shortcuts while the host window (not the WebView) has the focus.
    if (msg.message == WM_KEYDOWN || msg.message == WM_SYSKEYDOWN) {
      tureen_window *w = window_of(GetAncestor(msg.hwnd, GA_ROOT));
      if (known(w) && tureen_win_key(w, static_cast<UINT>(msg.wParam), msg.message == WM_SYSKEYDOWN, false))
        continue;
    }
    TranslateMessage(&msg);
    DispatchMessageW(&msg);
  }
  g_stopped = true;
  // No worker thread may outlive the loop, and calls that were never
  // delivered are destroyed here instead of leaking.
  tureen_win_modules_shutdown();
  g_posted.close();
  return g_exit_code;
}

void tureen_pal_quit(int code) {
  g_exit_code = code;
  g_stopped = true;
  PostQuitMessage(code);
}

tureen_status tureen_pal_post_main(tureen_main_fn fn, void *arg) {
  if (!fn) return TUREEN_INVALID_ARGUMENT;
  // The call owns copies of fn and arg; arg itself stays the caller's, and
  // on failure the call never runs.
  return post_call([fn, arg] { fn(arg); }) ? TUREEN_OK : TUREEN_ERROR;
}

uint64_t tureen_pal_timer_start(uint32_t ms, tureen_main_fn fn, void *arg) {
  if (!fn || !g_msg_hwnd) return 0;
  UINT_PTR id = g_next_timer++;
  if (!SetTimer(g_msg_hwnd, id, ms ? ms : 1, nullptr)) return 0;
  g_timers[id] = {fn, arg};
  return id;
}

void tureen_pal_timer_cancel(uint64_t timer) {
  auto it = g_timers.find(static_cast<UINT_PTR>(timer));
  if (it == g_timers.end()) return;
  KillTimer(g_msg_hwnd, it->first);
  g_timers.erase(it);
}

int64_t tureen_pal_now_ns(void) {
  LARGE_INTEGER c, f;
  QueryPerformanceCounter(&c);
  QueryPerformanceFrequency(&f);
  return static_cast<int64_t>(c.QuadPart / f.QuadPart * 1000000000 + c.QuadPart % f.QuadPart * 1000000000 / f.QuadPart);
}

tureen_status tureen_pal_scheme_register(const char *scheme) {
  // WebView2 serves the app from https://tureen.localhost/ instead of a
  // custom scheme (custom schemes need a registration at environment
  // creation and are not secure contexts for fetch bodies on all versions).
  if (!scheme || std::strcmp(scheme, "tureen") != 0) return TUREEN_UNSUPPORTED;
  return TUREEN_OK;
}

tureen_status tureen_pal_window_create(const tureen_window_desc *d, tureen_window **out) {
  if (!g_inited || !d || !out || !d->url) return TUREEN_INVALID_ARGUMENT;
  if (g_env_failed) return TUREEN_UNSUPPORTED;
  // Custom chrome and per-window themes need APIs Win32 does not expose for a
  // page drawn under the title bar. Report them instead of ignoring them.
  if (d->title_bar_style != TUREEN_TITLE_BAR_VISIBLE || d->hidden_title) return TUREEN_UNSUPPORTED;
  if (d->theme != TUREEN_THEME_SYSTEM) return TUREEN_UNSUPPORTED;
  COREWEBVIEW2_COLOR background{};
  bool has_background = false;
  if (d->background_color && *d->background_color) {
    if (!parse_color(d->background_color, &background)) return TUREEN_INVALID_ARGUMENT;
    has_background = true;
  }
  auto owned = std::make_unique<tureen_window>();
  tureen_window *w = owned.get();
  w->url = d->url;
  if (d->init_js) w->init_js.assign(d->init_js, d->init_js_len);
  w->devtools = d->devtools != 0;
  w->initial_load = d->initial_load;
  w->min_w = d->min_width > 0 ? d->min_width : 0;
  w->min_h = d->min_height > 0 ? d->min_height : 0;
  w->prevent_overflow = d->prevent_overflow != 0;
  w->has_background = has_background;
  w->background = background;
  std::string title = d->title ? d->title : "Tureen";
  int width = d->width > 0 ? d->width : 800;
  int height = d->height > 0 ? d->height : 600;
  UINT dpi = GetDpiForSystem();
  DWORD style = WS_OVERLAPPEDWINDOW;
  RECT frame{0, 0, MulDiv(width, static_cast<int>(dpi), 96), MulDiv(height, static_cast<int>(dpi), 96)};
  AdjustWindowRectExForDpi(&frame, style, FALSE, 0, dpi);
  int outer_w = frame.right - frame.left;
  int outer_h = frame.bottom - frame.top;
  int px = CW_USEDEFAULT, py = CW_USEDEFAULT;
  int logical_cw = width, logical_ch = height;
  if (d->has_position) {
    px = MulDiv(d->x, static_cast<int>(dpi), 96);
    py = MulDiv(d->y, static_cast<int>(dpi), 96);
    if (w->prevent_overflow) {
      int ax = 0, ay = 0, aw = 0, ah = 0;
      if (monitor_work_area_logical(d->x, d->y, logical_cw, logical_ch, &ax, &ay, &aw, &ah)) {
        int x = d->x, y = d->y;
        if (x < ax) x = ax;
        if (x > ax + aw - logical_cw) x = std::max(ax, ax + aw - logical_cw);
        if (y < ay) y = ay;
        if (y > ay + ah - logical_ch) y = std::max(ay, ay + ah - logical_ch);
        px = MulDiv(x, static_cast<int>(dpi), 96);
        py = MulDiv(y, static_cast<int>(dpi), 96);
      }
    }
  } else if (d->center) {
    int ax = 0, ay = 0, aw = 0, ah = 0;
    if (monitor_work_area_logical(0, 0, logical_cw, logical_ch, &ax, &ay, &aw, &ah)) {
      int x = ax + (aw - logical_cw) / 2;
      int y = ay + (ah - logical_ch) / 2;
      px = MulDiv(x, static_cast<int>(dpi), 96);
      py = MulDiv(y, static_cast<int>(dpi), 96);
    }
  }
  w->hwnd = CreateWindowExW(0, L"TureenWindow", widen(title).c_str(), style, px, py, outer_w, outer_h, nullptr,
                            nullptr, GetModuleHandleW(nullptr), nullptr);
  if (!w->hwnd) return TUREEN_ERROR;
  HWND hwnd = w->hwnd;
  tureen::safety::Handle<tureen_window> self = g_window_table.insert(std::move(owned));
  if (!self.valid()) {  // the table is full and destroyed the window object
    DestroyWindow(hwnd);
    return TUREEN_ERROR;
  }
  w->self = self;
  SetLastError(ERROR_SUCCESS);
  if (!SetWindowLongPtrW(hwnd, GWLP_USERDATA, static_cast<LONG_PTR>(tureen::pal_win::to_userdata(self))) &&
      GetLastError() != ERROR_SUCCESS) {
    g_window_table.destroy(self);
    DestroyWindow(hwnd);
    return TUREEN_ERROR;
  }
  g_windows.insert(w);
  w->start_maximized = d->maximized != 0 && d->hidden;
  // A hidden window still gets its WebView controller and loads the page.
  if (!d->hidden) {
    ShowWindow(w->hwnd, d->maximized ? SW_SHOWMAXIMIZED : SW_SHOW);
  } else {
    ShowWindow(w->hwnd, SW_HIDE);
  }
  // Controller creation is asynchronous, so the core registers the window
  // before any callback for it can run.
  if (g_env)
    create_controller(w);
  else
    g_waiting_env.insert(w);
  *out = w;
  return TUREEN_OK;
}

tureen_status tureen_pal_window_close(tureen_window *w) {
  if (!known(w)) return TUREEN_INVALID_ARGUMENT;
  // Modal dialogs and menus first, so they end before their owner.
  tureen_win_window_closing(w);
  DestroyWindow(w->hwnd);
  return TUREEN_OK;
}

tureen_status tureen_pal_window_set_title(tureen_window *w, const char *title) {
  if (!known(w) || !title) return TUREEN_INVALID_ARGUMENT;
  SetWindowTextW(w->hwnd, widen(title, std::strlen(title)).c_str());
  return TUREEN_OK;
}

tureen_status tureen_pal_window_set_size(tureen_window *w, int width, int height) {
  if (!known(w) || width <= 0 || height <= 0) return TUREEN_INVALID_ARGUMENT;
  // Logical content size -> physical outer size for the window's DPI.
  UINT dpi = GetDpiForWindow(w->hwnd);
  RECT r{0, 0, MulDiv(width, static_cast<int>(dpi), 96), MulDiv(height, static_cast<int>(dpi), 96)};
  DWORD style = static_cast<DWORD>(GetWindowLongPtrW(w->hwnd, GWL_STYLE));
  DWORD ex = static_cast<DWORD>(GetWindowLongPtrW(w->hwnd, GWL_EXSTYLE));
  AdjustWindowRectExForDpi(&r, style, FALSE, ex, dpi);
  SetWindowPos(w->hwnd, nullptr, 0, 0, r.right - r.left, r.bottom - r.top, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
  return TUREEN_OK;
}

tureen_status tureen_pal_window_set_theme(tureen_window *w, int theme) {
  if (!known(w)) return TUREEN_INVALID_ARGUMENT;
  if (theme == TUREEN_THEME_SYSTEM) return TUREEN_OK;  // already follows the OS
  if (theme != TUREEN_THEME_LIGHT && theme != TUREEN_THEME_DARK) return TUREEN_INVALID_ARGUMENT;
  return TUREEN_UNSUPPORTED;
}

tureen_status tureen_pal_window_get_size(tureen_window *w, int *width, int *height) {
  if (!known(w) || !width || !height) return TUREEN_INVALID_ARGUMENT;
  RECT r{};
  GetClientRect(w->hwnd, &r);
  UINT dpi = GetDpiForWindow(w->hwnd);
  *width = MulDiv(r.right - r.left, 96, static_cast<int>(dpi));
  *height = MulDiv(r.bottom - r.top, 96, static_cast<int>(dpi));
  return TUREEN_OK;
}

tureen_status tureen_pal_window_focus(tureen_window *w) {
  if (!known(w)) return TUREEN_INVALID_ARGUMENT;
  ShowWindow(w->hwnd, IsIconic(w->hwnd) ? SW_RESTORE : SW_SHOW);
  SetForegroundWindow(w->hwnd);
  return TUREEN_OK;
}

tureen_status tureen_pal_window_set_visible(tureen_window *w, int visible) {
  if (!known(w)) return TUREEN_INVALID_ARGUMENT;
  if (visible) {
    if (w->start_maximized) {
      w->start_maximized = false;
      ShowWindow(w->hwnd, SW_SHOWMAXIMIZED);
    } else {
      ShowWindow(w->hwnd, SW_SHOW);
    }
  } else {
    ShowWindow(w->hwnd, SW_HIDE);
  }
  return TUREEN_OK;
}

tureen_status tureen_pal_window_get_position(tureen_window *w, int *x, int *y) {
  if (!present(w) || !x || !y) return TUREEN_INVALID_ARGUMENT;
  RECT r{};
  if (!GetWindowRect(w->hwnd, &r)) return TUREEN_ERROR;
  UINT dpi = GetDpiForWindow(w->hwnd);
  if (!dpi) dpi = 96;
  *x = MulDiv(r.left, 96, static_cast<int>(dpi));
  *y = MulDiv(r.top, 96, static_cast<int>(dpi));
  return TUREEN_OK;
}

tureen_status tureen_pal_window_set_position(tureen_window *w, int x, int y) {
  if (!known(w)) return TUREEN_INVALID_ARGUMENT;
  if (w->prevent_overflow) {
    int width = 0, height = 0;
    if (tureen_pal_window_get_size(w, &width, &height) == TUREEN_OK) {
      int ax = 0, ay = 0, aw = 0, ah = 0;
      if (monitor_work_area_logical(x, y, width, height, &ax, &ay, &aw, &ah)) {
        if (x < ax) x = ax;
        if (x > ax + aw - width) x = std::max(ax, ax + aw - width);
        if (y < ay) y = ay;
        if (y > ay + ah - height) y = std::max(ay, ay + ah - height);
      }
    }
  }
  UINT dpi = GetDpiForWindow(w->hwnd);
  if (!dpi) dpi = 96;
  SetWindowPos(w->hwnd, nullptr, MulDiv(x, static_cast<int>(dpi), 96), MulDiv(y, static_cast<int>(dpi), 96), 0, 0,
               SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
  return TUREEN_OK;
}

tureen_status tureen_pal_window_start_drag(tureen_window *w) {
  if (!known(w)) return TUREEN_INVALID_ARGUMENT;
  // The page message arrives outside the window procedure's mouse handling;
  // start the system move only while the primary button is held.
  if (!(GetKeyState(VK_LBUTTON) & 0x8000)) return TUREEN_UNSUPPORTED;
  ReleaseCapture();
  SendMessageW(w->hwnd, WM_NCLBUTTONDOWN, HTCAPTION, 0);
  return TUREEN_OK;
}

tureen_status tureen_pal_window_set_maximized(tureen_window *w, int maximized) {
  if (!known(w)) return TUREEN_INVALID_ARGUMENT;
  if (!IsWindowVisible(w->hwnd)) {
    w->start_maximized = maximized != 0;
    return TUREEN_OK;
  }
  w->start_maximized = false;
  ShowWindow(w->hwnd, maximized ? SW_MAXIMIZE : SW_RESTORE);
  return TUREEN_OK;
}

tureen_status tureen_pal_window_get_maximized(tureen_window *w, int *maximized) {
  if (!present(w) || !maximized) return TUREEN_INVALID_ARGUMENT;
  *maximized = (IsZoomed(w->hwnd) || w->start_maximized) ? 1 : 0;
  return TUREEN_OK;
}

tureen_status tureen_pal_window_get_fullscreen(tureen_window *, int *) { return TUREEN_UNSUPPORTED; }

tureen_status tureen_pal_window_get_decorations(tureen_window *w, int *decorations) {
  if (!present(w) || !decorations) return TUREEN_INVALID_ARGUMENT;
  LONG_PTR style = GetWindowLongPtrW(w->hwnd, GWL_STYLE);
  *decorations = (style & WS_CAPTION) == WS_CAPTION ? 1 : 0;
  return TUREEN_OK;
}

tureen_status tureen_pal_screen_work_area(int x, int y, int width, int height, int *area_x, int *area_y,
                                          int *area_width, int *area_height) {
  if (!area_x || !area_y || !area_width || !area_height) return TUREEN_INVALID_ARGUMENT;
  if (!monitor_work_area_logical(x, y, width, height, area_x, area_y, area_width, area_height))
    return TUREEN_UNSUPPORTED;
  return TUREEN_OK;
}

// Dev runtime screenshots are implemented on Linux only (Phase 4).
const char *tureen_pal_webview_version(void) { return "WebView2"; }

tureen_status tureen_pal_window_snapshot(tureen_window *, tureen_snapshot_done, void *) {
  return TUREEN_UNSUPPORTED;
}

tureen_status tureen_pal_webview_eval(tureen_window *w, const char *js, size_t len) {
  if (!known(w) || !js) return TUREEN_INVALID_ARGUMENT;
  if (!w->wv) return TUREEN_ERROR;
  w->wv->ExecuteScript(widen(js, len).c_str(), nullptr);
  return TUREEN_OK;
}

tureen_status tureen_pal_webview_post(tureen_window *w, const uint8_t *json, size_t len) {
  if (!json) return TUREEN_INVALID_ARGUMENT;
  std::string js = "window.__tureen_recv&&window.__tureen_recv(";
  js.append(reinterpret_cast<const char *>(json), len);
  js += ");";
  return tureen_pal_webview_eval(w, js.data(), js.size());
}

tureen_status tureen_pal_reply(tureen_reply *token, const uint8_t *json, size_t len) {
  auto r = g_replies.take(token);
  auto *w = r ? live(r->window) : nullptr;
  if (!w || !w->replies.erase(token)) return TUREEN_INVALID_ARGUMENT;
  std::string s = r->n + ":";
  s.append(reinterpret_cast<const char *>(json), len);
  if (w->wv) w->wv->PostWebMessageAsString(widen(s).c_str());
  return TUREEN_OK;
}

const char *tureen_pal_scheme_url(tureen_scheme_request *token) {
  auto *r = g_requests.get(token);
  return r ? r->url.c_str() : nullptr;
}
const char *tureen_pal_scheme_method(tureen_scheme_request *token) {
  auto *r = g_requests.get(token);
  return r ? r->method.c_str() : nullptr;
}
const char *tureen_pal_scheme_header(tureen_scheme_request *token, const char *name) {
  auto *r = g_requests.get(token);
  if (!r || !name) return nullptr;
  std::string key(name);
  for (char &c : key) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  auto cached = r->header_cache.find(key);
  if (cached != r->header_cache.end()) return cached->second.c_str();
  if (!r->headers) return nullptr;
  std::wstring wide = widen(std::string(name));
  LPWSTR value = nullptr;
  if (FAILED(r->headers->GetHeader(wide.c_str(), &value)) || !value) return nullptr;
  std::string text = narrow(value);
  CoTaskMemFree(value);
  auto [it, inserted] = r->header_cache.emplace(key, std::move(text));
  (void)inserted;
  return it->second.c_str();
}

tureen_status tureen_pal_scheme_body(tureen_scheme_request *token, const uint8_t **data, size_t *len) {
  auto *r = g_requests.get(token);
  if (!r || !data || !len) return TUREEN_INVALID_ARGUMENT;
  if (!r->body_ok) return TUREEN_ERROR;
  *data = reinterpret_cast<const uint8_t *>(r->body.data());
  *len = r->body.size();
  return TUREEN_OK;
}

namespace {
void finish_web_response(tureen_scheme_request *r, int status, const char *mime, const char *headers,
                         const uint8_t *data, size_t len) {
  std::string h = std::string("Content-Type: ") + (mime ? mime : "application/octet-stream") +
                  "\r\nCache-Control: no-store\r\nCross-Origin-Resource-Policy: same-origin";
  std::string csp;
  if (headers) {
    for (const char *p = headers; *p;) {
      const char *nl = std::strchr(p, '\n');
      size_t n = nl ? static_cast<size_t>(nl - p) : std::strlen(p);
      std::string line(p, n);
      p += n + (nl ? 1 : 0);
      if (!n || skip_header(line)) continue;
      if (starts_with_ci(line, "Content-Security-Policy:")) csp = line.substr(24);
      h += "\r\n" + line;
    }
  }
  std::string html;
  if (!csp.empty() && mime && starts_with_ci(mime, "text/html")) {
    html.assign(reinterpret_cast<const char *>(data), len);
    if (inject_csp_meta(html, csp)) {
      data = reinterpret_cast<const uint8_t *>(html.data());
      len = html.size();
    }
  }
  IStream *s = SHCreateMemStream(data, static_cast<UINT>(len));
  ICoreWebView2WebResourceResponse *resp = nullptr;
  const char *reason = status == 200 ? "OK" : status == 204 ? "No Content" : "Error";
  if (g_env && SUCCEEDED(g_env->CreateWebResourceResponse(s, status, widen(std::string(reason)).c_str(),
                                                          widen(h).c_str(), &resp)))
    r->args->put_Response(resp);
  release(resp);
  release(s);
}
}  // namespace

tureen_status tureen_pal_scheme_finish(tureen_scheme_request *token, int status, const char *mime, const char *headers,
                                       const uint8_t *data, size_t len) {
  auto r = g_requests.take(token);
  auto *w = r ? live(r->window) : nullptr;
  if (!w || !w->requests.erase(token)) return TUREEN_INVALID_ARGUMENT;
  finish_web_response(r.get(), status, mime, headers, data, len);
  return TUREEN_OK;
}

tureen_status tureen_pal_scheme_finish_stream(tureen_scheme_request *token, int status, const char *mime,
                                              const char *headers, uint64_t length, tureen_scheme_read read,
                                              void *ctx, tureen_scheme_release release) {
  if (!release) return TUREEN_INVALID_ARGUMENT;
  auto r = read ? g_requests.take(token) : nullptr;
  auto *w = r ? live(r->window) : nullptr;
  if (!w || !w->requests.erase(token)) {
    release(ctx);
    return TUREEN_INVALID_ARGUMENT;
  }
  // WebView2 responses take an IStream; SHCreateMemStream needs the body in
  // memory, so this platform still buffers large bodies.
  std::string body;
  if (length > static_cast<uint64_t>(std::numeric_limits<UINT>::max())) {
    release(ctx);
    return TUREEN_ERROR;
  }
  body.resize(static_cast<size_t>(length));
  uint64_t off = 0;
  bool ok = true;
  while (off < length) {
    size_t want = static_cast<size_t>(std::min<uint64_t>(1u << 20, length - off));
    size_t got = read(ctx, off, reinterpret_cast<uint8_t *>(&body[static_cast<size_t>(off)]), want);
    if (!got || got > want) {
      ok = false;
      break;
    }
    off += got;
  }
  release(ctx);
  if (ok)
    finish_web_response(r.get(), status, mime, headers, reinterpret_cast<const uint8_t *>(body.data()), body.size());
  else
    finish_web_response(r.get(), 500, "text/plain", nullptr,
                        reinterpret_cast<const uint8_t *>("read failed"), 11);
  return ok ? TUREEN_OK : TUREEN_ERROR;
}

tureen_status tureen_pal_scheme_fail(tureen_scheme_request *r, int status, const char *reason) {
  const char *text = reason ? reason : "";
  return tureen_pal_scheme_finish(r, status, "text/plain", nullptr, reinterpret_cast<const uint8_t *>(text),
                                  std::strlen(text));
}

}  // extern "C"
