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

#include <atomic>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cwchar>
#include <functional>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <utility>

#include "WebView2.h"
#include "pal_win_internal.h"
#include "tureen/pal.h"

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
I *make_cb(F fn) {
  return new Callback<I, A...>(std::function<HRESULT(A...)>(std::move(fn)));
}

template <class T>
void release(T *&p) {
  if (p) p->Release();
  p = nullptr;
}

}  // namespace

struct tureen_reply {
  tureen_window *w;
  std::string n;
};

struct tureen_scheme_request {
  tureen_window *w;
  ICoreWebView2WebResourceRequestedEventArgs *args = nullptr;
  ICoreWebView2Deferral *deferral = nullptr;
  std::string url, method, body;
  bool body_read = false, body_ok = true;
};

namespace {

tureen_pal_callbacks g_cb{};
bool g_inited = false;
std::atomic<bool> g_stopped{false};
std::atomic<HWND> g_msg_hwnd{nullptr};
ICoreWebView2Environment *g_env = nullptr;
bool g_env_failed = false;
std::set<tureen_window *> g_windows;
std::set<tureen_window *> g_waiting_env;  // created before the environment was ready
std::map<UINT_PTR, std::pair<tureen_main_fn, void *>> g_timers;
UINT_PTR g_next_timer = 1;
int g_exit_code = 0;

bool known(tureen_window *w) { return w && g_windows.count(w) && !w->closing; }

void run_posted(void *p) {
  std::unique_ptr<std::function<void()>> fn(static_cast<std::function<void()> *>(p));
  (*fn)();
}

void drop_request(tureen_scheme_request *r) {
  if (r->deferral) r->deferral->Complete();
  release(r->deferral);
  release(r->args);
  delete r;
}

void add_policy_handlers(tureen_window *w) {
  EventRegistrationToken tok;
  auto nav = [w](ICoreWebView2 *, ICoreWebView2NavigationStartingEventArgs *a) -> HRESULT {
    LPWSTR uri = nullptr;
    a->get_Uri(&uri);
    std::string u = to_app_url(narrow(uri));
    CoTaskMemFree(uri);
    if (w->closing || !g_cb.on_navigate(g_cb.ctx, w, u.c_str())) a->put_Cancel(TRUE);
    return S_OK;
  };
  w->wv->add_NavigationStarting(
      make_cb<ICoreWebView2NavigationStartingEventHandler, ICoreWebView2 *, ICoreWebView2NavigationStartingEventArgs *>(
          nav),
      &tok);
  w->wv->add_FrameNavigationStarting(
      make_cb<ICoreWebView2NavigationStartingEventHandler, ICoreWebView2 *, ICoreWebView2NavigationStartingEventArgs *>(
          nav),
      &tok);
  w->wv->add_NewWindowRequested(
      make_cb<ICoreWebView2NewWindowRequestedEventHandler, ICoreWebView2 *, ICoreWebView2NewWindowRequestedEventArgs *>(
          [](ICoreWebView2 *, ICoreWebView2NewWindowRequestedEventArgs *a) -> HRESULT {
            a->put_Handled(TRUE);  // no popups in Phase 2
            return S_OK;
          }),
      &tok);
  w->wv->add_PermissionRequested(
      make_cb<ICoreWebView2PermissionRequestedEventHandler, ICoreWebView2 *,
              ICoreWebView2PermissionRequestedEventArgs *>(
          [](ICoreWebView2 *, ICoreWebView2PermissionRequestedEventArgs *a) -> HRESULT {
            a->put_State(COREWEBVIEW2_PERMISSION_STATE_DENY);
            return S_OK;
          }),
      &tok);
  // Load failures and renderer crashes leave a blank window with no page
  // to report them, so say so on stderr.
  w->wv->add_NavigationCompleted(
      make_cb<ICoreWebView2NavigationCompletedEventHandler, ICoreWebView2 *,
              ICoreWebView2NavigationCompletedEventArgs *>(
          [w](ICoreWebView2 *, ICoreWebView2NavigationCompletedEventArgs *a) -> HRESULT {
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
          }),
      &tok);
  w->wv->add_ProcessFailed(
      make_cb<ICoreWebView2ProcessFailedEventHandler, ICoreWebView2 *, ICoreWebView2ProcessFailedEventArgs *>(
          [](ICoreWebView2 *, ICoreWebView2ProcessFailedEventArgs *a) -> HRESULT {
            COREWEBVIEW2_PROCESS_FAILED_KIND kind = COREWEBVIEW2_PROCESS_FAILED_KIND_BROWSER_PROCESS_EXITED;
            a->get_ProcessFailedKind(&kind);
            std::fprintf(stderr, "tureen: WebView2 process failed (kind %d)\n", static_cast<int>(kind));
            return S_OK;
          }),
      &tok);
  w->wv->add_ContentLoading(
      make_cb<ICoreWebView2ContentLoadingEventHandler, ICoreWebView2 *, ICoreWebView2ContentLoadingEventArgs *>(
          [w](ICoreWebView2 *, ICoreWebView2ContentLoadingEventArgs *) -> HRESULT {
            if (!w->closing) g_cb.on_document(g_cb.ctx, w);
            return S_OK;
          }),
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
          [w](ICoreWebView2 *, ICoreWebView2WebMessageReceivedEventArgs *a) -> HRESULT {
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
            size_t colon = text.find(':');
            if (colon == std::string::npos || colon == 0 || colon > 16) return S_OK;
            auto *r = new tureen_reply{w, text.substr(0, colon)};
            w->replies.insert(r);
            g_cb.on_message(g_cb.ctx, w, origin.c_str(), reinterpret_cast<const uint8_t *>(text.data() + colon + 1),
                            text.size() - colon - 1, r);
            return S_OK;
          }),
      &tok);
  w->wv->AddWebResourceRequestedFilter(L"https://tureen.localhost/*", COREWEBVIEW2_WEB_RESOURCE_CONTEXT_ALL);
  w->wv->add_WebResourceRequested(
      make_cb<ICoreWebView2WebResourceRequestedEventHandler, ICoreWebView2 *,
              ICoreWebView2WebResourceRequestedEventArgs *>(
          [w](ICoreWebView2 *, ICoreWebView2WebResourceRequestedEventArgs *a) -> HRESULT {
            if (w->closing) return S_OK;
            ICoreWebView2WebResourceRequest *req = nullptr;
            if (FAILED(a->get_Request(&req)) || !req) return S_OK;
            auto *r = new tureen_scheme_request{};
            r->w = w;
            LPWSTR uri = nullptr, method = nullptr;
            req->get_Uri(&uri);
            req->get_Method(&method);
            r->url = to_app_url(narrow(uri));
            r->method = method ? narrow(method) : "GET";
            CoTaskMemFree(uri);
            CoTaskMemFree(method);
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
            w->requests.insert(r);
            g_cb.on_scheme(g_cb.ctx, w, r);
            return S_OK;
          }),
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

void create_controller(tureen_window *w) {
  g_env->CreateCoreWebView2Controller(
      w->hwnd,
      make_cb<ICoreWebView2CreateCoreWebView2ControllerCompletedHandler, HRESULT, ICoreWebView2Controller *>(
          [w](HRESULT hr, ICoreWebView2Controller *ctrl) -> HRESULT {
            if (!known(w)) return S_OK;
            if (FAILED(hr) || !ctrl) {
              std::fprintf(stderr, "tureen: WebView2 controller failed (0x%08lx)\n", static_cast<unsigned long>(hr));
              DestroyWindow(w->hwnd);
              return S_OK;
            }
            w->ctrl = ctrl;
            ctrl->AddRef();
            ctrl->get_CoreWebView2(&w->wv);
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
                    [w](ICoreWebView2Controller *, ICoreWebView2AcceleratorKeyPressedEventArgs *a) -> HRESULT {
                      COREWEBVIEW2_KEY_EVENT_KIND kind = COREWEBVIEW2_KEY_EVENT_KIND_KEY_UP;
                      UINT vk = 0;
                      a->get_KeyEventKind(&kind);
                      a->get_VirtualKey(&vk);
                      bool sys = kind == COREWEBVIEW2_KEY_EVENT_KIND_SYSTEM_KEY_DOWN;
                      if ((kind == COREWEBVIEW2_KEY_EVENT_KIND_KEY_DOWN || sys) && known(w) && tureen_win_key(w, vk, sys, true))
                        a->put_Handled(TRUE);
                      return S_OK;
                    }),
                &tok);
            if (!w->init_js.empty()) w->wv->AddScriptToExecuteOnDocumentCreated(widen(w->init_js).c_str(), nullptr);
            add_policy_handlers(w);
            add_channel_handlers(w);
            w->wv->Navigate(widen(to_host_url(w->url)).c_str());
            return S_OK;
          }));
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
    reinterpret_cast<tureen_main_fn>(wp)(reinterpret_cast<void *>(lp));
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

LRESULT CALLBACK win_proc(HWND h, UINT m, WPARAM wp, LPARAM lp) {
  auto *w = reinterpret_cast<tureen_window *>(GetWindowLongPtrW(h, GWLP_USERDATA));
  switch (m) {
    case WM_SIZE:
      if (w && w->ctrl) {
        RECT rc;
        GetClientRect(h, &rc);
        w->ctrl->put_Bounds(rc);
      }
      return 0;
    case WM_COMMAND:
      if (w && known(w) && HIWORD(wp) == 0 && !lp && tureen_win_menu_command(w, LOWORD(wp))) return 0;
      break;
    case WM_DESTROY:
      if (w) {
        tureen_win_window_closing(w);
        w->closing = true;
        g_cb.on_close(g_cb.ctx, w);
        tureen_win_window_destroyed(w);
        for (auto *r : w->replies) delete r;
        for (auto *r : w->requests) drop_request(r);
        if (w->ctrl) w->ctrl->Close();
        release(w->wv);
        release(w->ctrl);
        g_windows.erase(w);
        g_waiting_env.erase(w);
        SetWindowLongPtrW(h, GWLP_USERDATA, 0);
        delete w;
      }
      return 0;
  }
  return DefWindowProcW(h, m, wp, lp);
}

}  // namespace

std::wstring tureen_win_widen(const char *s, size_t n) { return widen(s, n); }
std::wstring tureen_win_widen(const std::string &s) { return widen(s); }
std::string tureen_win_narrow(const wchar_t *w) { return narrow(w); }
bool tureen_win_known(tureen_window *w) { return known(w); }
bool tureen_win_post(std::function<void()> fn) {
  auto *p = new std::function<void()>(std::move(fn));
  if (tureen_pal_post_main(run_posted, p) == TUREEN_OK) return true;
  delete p;
  return false;
}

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
              for (auto *w : std::set<tureen_window *>(g_waiting_env)) DestroyWindow(w->hwnd);
              return S_OK;
            }
            g_env = env;
            env->AddRef();
            for (auto *w : std::set<tureen_window *>(g_waiting_env)) create_controller(w);
            g_waiting_env.clear();
            return S_OK;
          }));
  return FAILED(hr) ? TUREEN_UNSUPPORTED : TUREEN_OK;
}

int tureen_pal_run(void) {
  if (!g_inited) return 1;
  MSG msg;
  while (!g_stopped && GetMessageW(&msg, nullptr, 0, 0) > 0) {
    // Menu shortcuts while the host window (not the WebView) has the focus.
    if (msg.message == WM_KEYDOWN || msg.message == WM_SYSKEYDOWN) {
      auto *w = reinterpret_cast<tureen_window *>(GetWindowLongPtrW(GetAncestor(msg.hwnd, GA_ROOT), GWLP_USERDATA));
      if (known(w) && tureen_win_key(w, static_cast<UINT>(msg.wParam), msg.message == WM_SYSKEYDOWN, false))
        continue;
    }
    TranslateMessage(&msg);
    DispatchMessageW(&msg);
  }
  g_stopped = true;
  return g_exit_code;
}

void tureen_pal_quit(int code) {
  g_exit_code = code;
  g_stopped = true;
  PostQuitMessage(code);
}

tureen_status tureen_pal_post_main(tureen_main_fn fn, void *arg) {
  if (!fn) return TUREEN_INVALID_ARGUMENT;
  HWND h = g_msg_hwnd;
  if (g_stopped || !h) return TUREEN_ERROR;
  return PostMessageW(h, WM_TUREEN_POST, reinterpret_cast<WPARAM>(fn), reinterpret_cast<LPARAM>(arg)) ? TUREEN_OK
                                                                                                     : TUREEN_ERROR;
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
  auto *w = new tureen_window{};
  w->url = d->url;
  if (d->init_js) w->init_js.assign(d->init_js, d->init_js_len);
  w->devtools = d->devtools != 0;
  w->initial_load = d->initial_load;
  std::string title = d->title ? d->title : "Tureen";
  w->hwnd = CreateWindowExW(0, L"TureenWindow", widen(title).c_str(), WS_OVERLAPPEDWINDOW, CW_USEDEFAULT,
                            CW_USEDEFAULT, d->width > 0 ? d->width : 800, d->height > 0 ? d->height : 600, nullptr,
                            nullptr, GetModuleHandleW(nullptr), nullptr);
  if (!w->hwnd) {
    delete w;
    return TUREEN_ERROR;
  }
  SetWindowLongPtrW(w->hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(w));
  g_windows.insert(w);
  // A hidden window still gets its WebView controller and loads the page.
  if (!d->hidden) ShowWindow(w->hwnd, SW_SHOW);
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
  ShowWindow(w->hwnd, visible ? SW_SHOW : SW_HIDE);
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

tureen_status tureen_pal_reply(tureen_reply *r, const uint8_t *json, size_t len) {
  if (!r || !known(r->w) || !r->w->replies.erase(r)) return TUREEN_INVALID_ARGUMENT;
  std::string s = r->n + ":";
  s.append(reinterpret_cast<const char *>(json), len);
  if (r->w->wv) r->w->wv->PostWebMessageAsString(widen(s).c_str());
  delete r;
  return TUREEN_OK;
}

const char *tureen_pal_scheme_url(tureen_scheme_request *r) { return r ? r->url.c_str() : nullptr; }
const char *tureen_pal_scheme_method(tureen_scheme_request *r) { return r ? r->method.c_str() : nullptr; }

tureen_status tureen_pal_scheme_body(tureen_scheme_request *r, const uint8_t **data, size_t *len) {
  if (!r || !data || !len) return TUREEN_INVALID_ARGUMENT;
  if (!r->body_ok) return TUREEN_ERROR;
  *data = reinterpret_cast<const uint8_t *>(r->body.data());
  *len = r->body.size();
  return TUREEN_OK;
}

tureen_status tureen_pal_scheme_finish(tureen_scheme_request *r, int status, const char *mime, const char *headers,
                                       const uint8_t *data, size_t len) {
  if (!r || !known(r->w) || !r->w->requests.erase(r)) return TUREEN_INVALID_ARGUMENT;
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
  drop_request(r);
  return TUREEN_OK;
}

tureen_status tureen_pal_scheme_fail(tureen_scheme_request *r, int status, const char *reason) {
  const char *text = reason ? reason : "";
  return tureen_pal_scheme_finish(r, status, "text/plain", nullptr, reinterpret_cast<const uint8_t *>(text),
                                  std::strlen(text));
}

}  // extern "C"
