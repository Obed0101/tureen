/* E1 Windows shim: Win32 window + WebView2 through its C COM interface.
 * Assets are served from https://tureen.localhost/ via WebResourceRequested
 * (no listening socket). The loader is resolved from WebView2Loader.dll at
 * run time, or linked statically with TUREEN_WV2_STATIC (MSVC ABI only). Throwaway prototype code: static handler objects, no refcounting. */
#define COBJMACROS
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <objbase.h>
#include <shlwapi.h>
#include "WebView2.h"
#include "tureen_pal.h"

typedef HRESULT(STDAPICALLTYPE *CreateEnvFn)(PCWSTR, PCWSTR, ICoreWebView2EnvironmentOptions *,
                                             ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler *);

static HWND g_hwnd;
static ICoreWebView2Environment *g_env;
static ICoreWebView2Controller *g_ctrl;
static ICoreWebView2 *g_wv;
static const unsigned char *g_html;
static size_t g_len;
static tureen_on_message g_cb;
static wchar_t g_url[160];

static HRESULT STDMETHODCALLTYPE qi(void *self, REFIID riid, void **out) { (void)riid; *out = self; return S_OK; }
static ULONG STDMETHODCALLTYPE ref1(void *self) { (void)self; return 1; }

/* Message received ------------------------------------------------------ */
static HRESULT STDMETHODCALLTYPE on_msg(ICoreWebView2WebMessageReceivedEventHandler *self, ICoreWebView2 *sender,
                                        ICoreWebView2WebMessageReceivedEventArgs *args) {
  (void)self; (void)sender;
  LPWSTR w = NULL;
  char buf[4096];
  int quit = 0;
  if (SUCCEEDED(ICoreWebView2WebMessageReceivedEventArgs_TryGetWebMessageAsString(args, &w)) && w) {
    WideCharToMultiByte(CP_UTF8, 0, w, -1, buf, sizeof buf, NULL, NULL);
    CoTaskMemFree(w);
    quit = g_cb(buf);
  }
  ICoreWebView2_PostWebMessageAsString(g_wv, L"ok");
  if (quit) PostQuitMessage(0);
  return S_OK;
}
static ICoreWebView2WebMessageReceivedEventHandlerVtbl msg_vtbl = {
    (void *)qi, (void *)ref1, (void *)ref1, on_msg};
static ICoreWebView2WebMessageReceivedEventHandler msg_handler = {&msg_vtbl};

/* Asset requests -------------------------------------------------------- */
static HRESULT STDMETHODCALLTYPE on_res(ICoreWebView2WebResourceRequestedEventHandler *self, ICoreWebView2 *sender,
                                        ICoreWebView2WebResourceRequestedEventArgs *args) {
  (void)self; (void)sender;
  IStream *s = SHCreateMemStream(g_html, (UINT)g_len);
  ICoreWebView2WebResourceResponse *resp = NULL;
  ICoreWebView2Environment_CreateWebResourceResponse(g_env, s, 200, L"OK", L"Content-Type: text/html", &resp);
  ICoreWebView2WebResourceRequestedEventArgs_put_Response(args, resp);
  if (resp) ICoreWebView2WebResourceResponse_Release(resp);
  if (s) IStream_Release(s);
  return S_OK;
}
static ICoreWebView2WebResourceRequestedEventHandlerVtbl res_vtbl = {
    (void *)qi, (void *)ref1, (void *)ref1, on_res};
static ICoreWebView2WebResourceRequestedEventHandler res_handler = {&res_vtbl};

/* Controller created ---------------------------------------------------- */
static HRESULT STDMETHODCALLTYPE on_ctrl(ICoreWebView2CreateCoreWebView2ControllerCompletedHandler *self, HRESULT hr,
                                         ICoreWebView2Controller *ctrl) {
  (void)self;
  if (FAILED(hr) || !ctrl) { PostQuitMessage(2); return S_OK; }
  EventRegistrationToken tok;
  RECT r;
  g_ctrl = ctrl;
  ICoreWebView2Controller_AddRef(ctrl);
  ICoreWebView2Controller_get_CoreWebView2(ctrl, &g_wv);
  GetClientRect(g_hwnd, &r);
  ICoreWebView2Controller_put_Bounds(ctrl, r);
  ICoreWebView2_AddWebResourceRequestedFilter(g_wv, L"https://tureen.localhost/*", COREWEBVIEW2_WEB_RESOURCE_CONTEXT_ALL);
  ICoreWebView2_add_WebResourceRequested(g_wv, &res_handler, &tok);
  ICoreWebView2_add_WebMessageReceived(g_wv, &msg_handler, &tok);
  ICoreWebView2_Navigate(g_wv, g_url);
  return S_OK;
}
static ICoreWebView2CreateCoreWebView2ControllerCompletedHandlerVtbl ctrl_vtbl = {
    (void *)qi, (void *)ref1, (void *)ref1, on_ctrl};
static ICoreWebView2CreateCoreWebView2ControllerCompletedHandler ctrl_handler = {&ctrl_vtbl};

/* Environment created --------------------------------------------------- */
static HRESULT STDMETHODCALLTYPE on_env(ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler *self, HRESULT hr,
                                        ICoreWebView2Environment *env) {
  (void)self;
  if (FAILED(hr) || !env) { PostQuitMessage(1); return S_OK; }
  g_env = env;
  ICoreWebView2Environment_AddRef(env);
  ICoreWebView2Environment_CreateCoreWebView2Controller(env, g_hwnd, &ctrl_handler);
  return S_OK;
}
static ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandlerVtbl env_vtbl = {
    (void *)qi, (void *)ref1, (void *)ref1, on_env};
static ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler env_handler = {&env_vtbl};

static LRESULT CALLBACK wndproc(HWND h, UINT m, WPARAM w, LPARAM l) {
  if (m == WM_SIZE && g_ctrl) {
    RECT r;
    GetClientRect(h, &r);
    ICoreWebView2Controller_put_Bounds(g_ctrl, r);
    return 0;
  }
  if (m == WM_DESTROY) { PostQuitMessage(0); return 0; }
  return DefWindowProcW(h, m, w, l);
}

long long tureen_pal_now_ns(void) {
  LARGE_INTEGER c, f;
  QueryPerformanceCounter(&c);
  QueryPerformanceFrequency(&f);
  return (long long)((double)c.QuadPart * 1e9 / (double)f.QuadPart);
}

int tureen_pal_run(const unsigned char *html, size_t len, const char *mode, tureen_on_message cb) {
  g_html = html; g_len = len; g_cb = cb;
  wsprintfW(g_url, L"https://tureen.localhost/index.html?mode=%S", mode);
  CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);

  WNDCLASSW wc = {0};
  wc.lpfnWndProc = wndproc;
  wc.hInstance = GetModuleHandleW(NULL);
  wc.lpszClassName = L"TureenE1";
  RegisterClassW(&wc);
  g_hwnd = CreateWindowExW(0, L"TureenE1", L"Tureen E1", WS_OVERLAPPEDWINDOW, CW_USEDEFAULT, CW_USEDEFAULT, 800, 600,
                           NULL, NULL, wc.hInstance, NULL);
  ShowWindow(g_hwnd, SW_SHOW);

#ifdef TUREEN_WV2_STATIC
  /* Microsoft's static loader (WebView2LoaderStatic.lib): no DLL to ship. */
  CreateEnvFn create = &CreateCoreWebView2EnvironmentWithOptions;
#else
  HMODULE loader = LoadLibraryW(L"WebView2Loader.dll");
  CreateEnvFn create = loader ? (CreateEnvFn)(void *)GetProcAddress(loader, "CreateCoreWebView2EnvironmentWithOptions") : NULL;
#endif
  if (!create || FAILED(create(NULL, NULL, NULL, &env_handler))) return 3;

  MSG msg;
  while (GetMessageW(&msg, NULL, 0, 0) > 0) {
    TranslateMessage(&msg);
    DispatchMessageW(&msg);
  }
  return (int)msg.wParam;
}
