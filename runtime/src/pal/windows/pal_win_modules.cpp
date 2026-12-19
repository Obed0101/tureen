// Windows PAL for the standard modules (include/tureen/pal_modules.h):
//  - dialogs:       IFileOpenDialog / IFileSaveDialog, MessageBoxW
//  - clipboard:     CF_UNICODETEXT, "HTML Format" (CF_HTML) and "PNG"
//  - shell:         ShellExecuteExW; local file URLs only, never executable types
//  - appearance:    the current DWM accent value (the value UISettings reports)
//  - notifications: a Shell_NotifyIconW balloon (Windows 10 and 11 show it as
//                   a toast); no AppUserModelID or Start menu shortcut needed
//  - menus:         Win32 menu bar and TrackPopupMenuEx; shortcuts come from
//                   AcceleratorKeyPressed while the WebView has the focus
//  - drops:         files dropped on the page reach the host as File objects
//                   (postMessageWithAdditionalObjects) and their paths; drag
//                   phases arrive as messages from the DOM, not IDropTarget
//  - tray:          Shell_NotifyIconW; the PNG icon via CreateIconFromResourceEx
//  - http:          WinHTTP on a worker thread, no automatic redirects,
//                   no cookies, no automatic authentication
#include <windows.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shlwapi.h>
#include <shobjidl.h>
#include <windowsx.h>
#include <winhttp.h>

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cwchar>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include "pal_win_internal.h"
#include "pal_win_safety.h"
#include "tureen/pal_modules.h"

#ifndef WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_3
#define WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_3 0x00002000
#endif
#ifndef WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY
#define WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY 4
#endif

namespace {

tureen_pal_module_callbacks g_mcb{};

std::wstring widen(const std::string &s) { return tureen_win_widen(s); }
std::string narrow(const wchar_t *w) { return tureen_win_narrow(w); }

// Copies into a fixed WCHAR field without splitting a surrogate pair.
template <size_t N>
void copy_field(WCHAR (&dst)[N], const std::wstring &src) {
  size_t n = src.size() < N - 1 ? src.size() : N - 1;
  if (n && n < src.size() && src[n - 1] >= 0xD800 && src[n - 1] <= 0xDBFF) n--;
  std::wmemcpy(dst, src.data(), n);
  dst[n] = 0;
}

// ---- pending operations that must finish when their window closes ----

struct Pending {
  tureen_window *w = nullptr;
  std::unique_ptr<std::function<void()>> entry;
  ~Pending() { detach(); }
  void attach(tureen_window *win, std::function<void()> f) {
    w = win;
    entry = std::make_unique<std::function<void()>>(std::move(f));
    w->pending.insert(entry.get());
  }
  void detach() {
    if (w && entry) {
      w->pending.erase(entry.get());
    }
    entry = nullptr;
    w = nullptr;
  }
};

// ---- menus ----

// GTK-style labels: "_File" marks the mnemonic, "__" is a literal underscore.
std::wstring menu_text(const char *label, wchar_t *mnemonic = nullptr) {
  std::string in = label ? label : "", out;
  for (size_t i = 0; i < in.size(); i++) {
    char c = in[i];
    if (c == '&') {
      out += "&&";
    } else if (c == '_') {
      if (i + 1 < in.size() && in[i + 1] == '_') {
        out += '_';
        i++;
      } else {
        out += '&';
        if (mnemonic && i + 1 < in.size() && !*mnemonic)
          *mnemonic = static_cast<wchar_t>(std::tolower(static_cast<unsigned char>(in[i + 1])));
      }
    } else {
      out += c;
    }
  }
  return widen(out);
}

struct KeyName {
  const char *name;
  UINT vk;
};
const KeyName kKeys[] = {
    {"Delete", VK_DELETE}, {"Del", VK_DELETE},     {"Insert", VK_INSERT},  {"Home", VK_HOME},
    {"End", VK_END},       {"PageUp", VK_PRIOR},   {"PageDown", VK_NEXT},  {"Up", VK_UP},
    {"Down", VK_DOWN},     {"Left", VK_LEFT},      {"Right", VK_RIGHT},    {"Escape", VK_ESCAPE},
    {"Esc", VK_ESCAPE},    {"Tab", VK_TAB},        {"Space", VK_SPACE},    {"Return", VK_RETURN},
    {"Enter", VK_RETURN},  {"Backspace", VK_BACK}, {"Plus", VK_OEM_PLUS},  {"Minus", VK_OEM_MINUS},
    {"Comma", VK_OEM_COMMA}, {"Period", VK_OEM_PERIOD},
};

bool same_ci(const std::string &a, const char *b) {
  if (a.size() != std::strlen(b)) return false;
  for (size_t i = 0; i < a.size(); i++)
    if (std::tolower(static_cast<unsigned char>(a[i])) != std::tolower(static_cast<unsigned char>(b[i]))) return false;
  return true;
}

// "Ctrl+Shift+S" -> key and modifiers; `shown` is the text after the tab.
bool parse_accel(const char *a, tureen_win_accel &out, std::string &shown) {
  std::vector<std::string> parts;
  std::string part;
  for (const char *p = a; p && *p; p++) {
    if (*p == '+' && !part.empty()) {
      parts.push_back(part);
      part.clear();
    } else if (*p != '+') {
      part += *p;
    }
  }
  if (!part.empty()) parts.push_back(part);
  if (parts.empty()) return false;
  for (size_t i = 0; i + 1 < parts.size(); i++) {
    const std::string &m = parts[i];
    if (same_ci(m, "Ctrl") || same_ci(m, "Control") || same_ci(m, "CmdOrCtrl") || same_ci(m, "CommandOrControl"))
      out.ctrl = true;
    else if (same_ci(m, "Shift"))
      out.shift = true;
    else if (same_ci(m, "Alt") || same_ci(m, "Option"))
      out.alt = true;
    else if (same_ci(m, "Super") || same_ci(m, "Meta") || same_ci(m, "Win"))
      out.win = true;
    else
      return false;
  }
  std::string key = parts.back();
  if (key.size() == 1) {
    unsigned char c = static_cast<unsigned char>(key[0]);
    if (std::isalpha(c)) {
      out.vk = static_cast<UINT>(std::toupper(c));
      key[0] = static_cast<char>(std::toupper(c));
    } else if (std::isdigit(c)) {
      out.vk = c;
    } else {
      SHORT s = VkKeyScanW(static_cast<WCHAR>(c));
      if (s == -1) return false;
      out.vk = LOBYTE(s);
    }
  } else if ((key[0] == 'F' || key[0] == 'f') && key.size() <= 3 && std::isdigit(static_cast<unsigned char>(key[1]))) {
    int n = std::atoi(key.c_str() + 1);
    if (n < 1 || n > 24) return false;
    out.vk = static_cast<UINT>(VK_F1 + n - 1);
  } else {
    for (const KeyName &k : kKeys)
      if (same_ci(key, k.name)) out.vk = k.vk;
    if (!out.vk) return false;
  }
  shown.clear();
  if (out.ctrl) shown += "Ctrl+";
  if (out.shift) shown += "Shift+";
  if (out.alt) shown += "Alt+";
  if (out.win) shown += "Win+";
  shown += key;
  return true;
}

// Roles without a direct Win32 action stay visible but unavailable; they must
// not run a different command.
bool win_role_supported(const char *role) {
  return role && (std::strcmp(role, "quit") == 0 || std::strcmp(role, "close") == 0 ||
                  std::strcmp(role, "minimize") == 0 || std::strcmp(role, "zoom") == 0);
}

bool win_run_role(tureen_window *w, const std::string &role) {
  if (!w || !tureen_win_known(w)) return false;
  if (role == "quit") {
    tureen_win_request_quit();
  } else if (role == "close") {
    PostMessageW(w->hwnd, WM_CLOSE, 0, 0);  // the P4b gate
  } else if (role == "minimize") {
    ShowWindow(w->hwnd, SW_MINIMIZE);
  } else if (role == "zoom") {
    ShowWindow(w->hwnd, IsZoomed(w->hwnd) ? SW_RESTORE : SW_MAXIMIZE);
  } else {
    return false;
  }
  return true;
}

// Fills `menu` from `items`; command ids start at `next`.
void fill_menu(HMENU menu, const tureen_menu_item *items, size_t count, tureen_window *w,
               std::map<UINT, tureen_win_command> &cmds, std::vector<tureen_win_accel> *accels, UINT &next,
               std::wstring *mnemonics) {
  for (size_t i = 0; i < count; i++) {
    const tureen_menu_item &m = items[i];
    if (m.label && std::strcmp(m.label, "-") == 0) {
      AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
      continue;
    }
    UINT flags = MF_STRING | (m.enabled ? 0 : MF_GRAYED) | (m.checked == 1 ? MF_CHECKED : 0);
    wchar_t mn = 0;
    std::wstring text = menu_text(m.label, mnemonics ? &mn : nullptr);
    if (mn && mnemonics) *mnemonics += mn;
    if (m.items) {
      // A non-null items pointer is a submenu even when it is empty. The
      // `app` role is a plain container on Windows.
      HMENU sub = CreatePopupMenu();
      fill_menu(sub, m.items, m.count, w, cmds, accels, next, nullptr);
      AppendMenuW(menu, flags | MF_POPUP, reinterpret_cast<UINT_PTR>(sub), text.c_str());
      continue;
    }
    UINT cmd = 0;
    const bool role = m.role && *m.role;
    if (role && !win_role_supported(m.role)) flags |= MF_GRAYED;
    if ((role && win_role_supported(m.role)) || (!role && m.id && *m.id)) {
      if (next < 0xF000) {
        cmd = next++;
        cmds[cmd] = tureen_win_command{role ? std::string() : std::string(m.id), m.checked >= 0,
                                       role ? std::string(m.role) : std::string()};
        tureen_win_accel a;
        std::string shown;
        if (!role && accels && m.accelerator && parse_accel(m.accelerator, a, shown)) {
          a.command = cmd;
          accels->push_back(a);
          text += L"\t" + widen(shown);
        }
      }
    }
    AppendMenuW(menu, flags, cmd, text.c_str());
  }
}

// Shows `menu` at the cursor and returns the picked command (0: dismissed).
UINT track_menu(HMENU menu, HWND owner, int x, int y) {
  SetForegroundWindow(owner);
  UINT cmd = static_cast<UINT>(
      TrackPopupMenuEx(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON | TPM_NONOTIFY, x, y, owner, nullptr));
  PostMessageW(owner, WM_NULL, 0, 0);  // closes the menu correctly next time (KB135788)
  return cmd;
}

// ---- tray and notifications: one hidden window owns both icons ----

constexpr UINT WM_TUREEN_TRAY = WM_APP + 2;
constexpr UINT kTrayIcon = 1, kNoteIcon = 2;
HWND g_aux = nullptr;
UINT g_taskbar_created = 0;

struct TrayItem {
  std::string id, label;
  bool enabled = true;
  int checked = -1;
  std::vector<TrayItem> children;
};

struct Tray {
  std::wstring tooltip;
  HICON icon = nullptr;  // ours; null: the app icon
  ~Tray() { if (icon) DestroyIcon(icon); }
  std::vector<TrayItem> items;
  bool added = false;
};
std::unique_ptr<Tray> g_tray;
bool g_note_added = false;
uint64_t g_note_current = 0, g_next_note = 1;

HICON app_icon() {
  HICON i = LoadIconW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(1));
  return i ? i : LoadIconW(nullptr, IDI_APPLICATION);
}

bool shell_tray_present() { return FindWindowW(L"Shell_TrayWnd", nullptr) != nullptr; }

bool tray_apply(bool add) {
  NOTIFYICONDATAW n{};
  n.cbSize = sizeof n;
  n.hWnd = g_aux;
  n.uID = kTrayIcon;
  n.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP | NIF_SHOWTIP;
  n.uCallbackMessage = WM_TUREEN_TRAY;
  n.hIcon = g_tray->icon ? g_tray->icon : app_icon();
  copy_field(n.szTip, g_tray->tooltip);
  if (!Shell_NotifyIconW(add ? NIM_ADD : NIM_MODIFY, &n)) return false;
  if (add) {
    n.uVersion = NOTIFYICON_VERSION_4;
    Shell_NotifyIconW(NIM_SETVERSION, &n);
  }
  return true;
}

void note_remove() {
  if (!g_note_added) return;
  NOTIFYICONDATAW n{};
  n.cbSize = sizeof n;
  n.hWnd = g_aux;
  n.uID = kNoteIcon;
  Shell_NotifyIconW(NIM_DELETE, &n);
  g_note_added = false;
}

void fill_tray_menu(HMENU menu, const std::vector<TrayItem> &items, std::map<UINT, std::string> &ids, UINT &next) {
  for (const TrayItem &t : items) {
    if (t.label == "-") {
      AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
      continue;
    }
    UINT flags = MF_STRING | (t.enabled ? 0 : MF_GRAYED) | (t.checked == 1 ? MF_CHECKED : 0);
    std::wstring text = menu_text(t.label.c_str());
    if (!t.children.empty()) {
      HMENU sub = CreatePopupMenu();
      fill_tray_menu(sub, t.children, ids, next);
      AppendMenuW(menu, flags | MF_POPUP, reinterpret_cast<UINT_PTR>(sub), text.c_str());
      continue;
    }
    UINT cmd = 0;
    if (!t.id.empty()) {
      cmd = next++;
      ids[cmd] = t.id;
    }
    AppendMenuW(menu, flags, cmd, text.c_str());
  }
}

void tray_context_menu(int x, int y) {
  if (!g_tray) return;
  std::map<UINT, std::string> ids;
  UINT next = 1;
  HMENU menu = CreatePopupMenu();
  fill_tray_menu(menu, g_tray->items, ids, next);
  UINT cmd = ids.empty() ? 0 : track_menu(menu, g_aux, x, y);
  DestroyMenu(menu);
  auto it = ids.find(cmd);
  if (it != ids.end() && g_mcb.on_menu) g_mcb.on_menu(g_mcb.ctx, nullptr, it->second.c_str());
}

LRESULT CALLBACK aux_proc(HWND h, UINT m, WPARAM wp, LPARAM lp) {
  if (m == WM_TUREEN_TRAY) {
    UINT event = LOWORD(lp), icon = HIWORD(lp);
    if (icon == kTrayIcon && g_tray) {
      if (event == NIN_SELECT || event == NIN_KEYSELECT) {
        if (g_mcb.on_tray_click) g_mcb.on_tray_click(g_mcb.ctx);
      } else if (event == WM_CONTEXTMENU) {
        tray_context_menu(GET_X_LPARAM(wp), GET_Y_LPARAM(wp));
      }
    } else if (icon == kNoteIcon) {
      if (event == NIN_BALLOONUSERCLICK && g_note_current && g_mcb.on_notification_click)
        g_mcb.on_notification_click(g_mcb.ctx, g_note_current);
      if (event == NIN_BALLOONUSERCLICK || event == NIN_BALLOONTIMEOUT || event == NIN_BALLOONHIDE) {
        g_note_current = 0;
        note_remove();
      }
    }
    return 0;
  }
  if (g_taskbar_created && m == g_taskbar_created) {  // Explorer restarted
    g_note_added = false;
    if (g_tray) g_tray->added = tray_apply(true);
    return 0;
  }
  return DefWindowProcW(h, m, wp, lp);
}

// ---- clipboard ----

bool open_clipboard() {
  for (int i = 0; i < 40; i++) {  // another program may hold it briefly
    if (OpenClipboard(g_aux)) return true;
    Sleep(5);
  }
  return false;
}

UINT html_format() {
  static UINT f = RegisterClipboardFormatW(L"HTML Format");
  return f;
}
UINT png_format() {
  static UINT f = RegisterClipboardFormatW(L"PNG");
  return f;
}

// A view of `count` elements of a block returned by GlobalLock.
template <class T>
tureen::safety::Span<T> locked_span(void *p, size_t count) {
  // SAFETY: p comes from GlobalLock on a block of at least count * sizeof(T)
  // bytes: set_bytes allocated it with that size, read_clipboard derives
  // count from GlobalSize. GlobalLock returns memory aligned for any
  // fundamental type, and the block stays locked while the span is used.
  TUREEN_UNSAFE_BEGIN("view of a locked HGLOBAL block");
  return tureen::safety::Span<T>::from_raw(static_cast<T *>(p), count);
  TUREEN_UNSAFE_END();
}

template <class T>
bool set_bytes(UINT format, tureen::safety::Span<const T> data) {
  std::optional<size_t> bytes = tureen::safety::checked_mul<size_t>(data.size(), sizeof(T));
  if (!bytes) return false;
  HGLOBAL g = GlobalAlloc(GMEM_MOVEABLE, *bytes ? *bytes : 1);
  if (!g) return false;
  void *p = GlobalLock(g);
  if (!p) {
    GlobalFree(g);
    return false;
  }
  bool copied = tureen::safety::try_copy(locked_span<T>(p, data.size()), data);
  GlobalUnlock(g);
  if (!copied || !SetClipboardData(format, g)) {
    GlobalFree(g);
    return false;
  }
  return true;  // the clipboard owns g now
}

bool set_text(const std::string &utf8) {
  std::wstring w = widen(utf8);
  w.push_back(L'\0');  // CF_UNICODETEXT ends with a null character
  return set_bytes<wchar_t>(CF_UNICODETEXT, tureen::safety::Span<const wchar_t>(w));
}

bool read_clipboard(tureen_clip_kind kind, std::string &out) {
  out.clear();
  if (!open_clipboard()) return false;
  UINT format = kind == TUREEN_CLIP_TEXT ? CF_UNICODETEXT : kind == TUREEN_CLIP_HTML ? html_format() : png_format();
  HANDLE g = IsClipboardFormatAvailable(format) ? GetClipboardData(format) : nullptr;
  if (g) {
    size_t size = GlobalSize(g);  // bytes; the data comes from another process
    void *p = GlobalLock(g);
    if (p && size <= (64u << 20)) {
      if (kind == TUREEN_CLIP_TEXT) {
        tureen::safety::Span<const wchar_t> w = locked_span<const wchar_t>(p, size / sizeof(wchar_t));
        std::wstring s(w.begin(), std::find(w.begin(), w.end(), L'\0'));
        out = narrow(s.c_str());
      } else {
        tureen::safety::Span<const char> bytes = locked_span<const char>(p, size);
        out.assign(bytes.begin(), bytes.end());
        if (kind == TUREEN_CLIP_HTML) {
          size_t nul = out.find('\0');
          if (nul != std::string::npos) out.resize(nul);
          out = tureen::pal_win::html_fragment(out);
        }
      }
    }
    if (p) GlobalUnlock(g);
  }
  CloseClipboard();
  return true;
}

// ---- shell ----

bool starts_ci(const std::string &s, const char *prefix) {
  size_t n = std::strlen(prefix);
  return s.size() >= n && same_ci(s.substr(0, n), prefix);
}

// ShellExecute runs programs and scripts; the default handler of these types
// is the program itself. AssocIsDangerous covers the types Windows itself
// treats as unsafe; the list adds the common ones in case a policy changed it.
bool executable_type(const wchar_t *path) {
  const wchar_t *ext = PathFindExtensionW(path);
  if (!ext || !*ext) return false;
  if (AssocIsDangerous(ext)) return true;
  static const wchar_t *kTypes[] = {
      L".exe", L".com", L".bat", L".cmd", L".scr", L".pif", L".cpl", L".msi", L".msp", L".mst", L".msc", L".lnk",
      L".url", L".hta", L".js", L".jse", L".vbs", L".vbe", L".wsf", L".wsh", L".ws", L".ps1", L".psm1", L".psd1",
      L".reg", L".inf", L".ins", L".jar", L".scf", L".appref-ms", L".application", L".settingcontent-ms",
      L".library-ms", L".search-ms", L".appx", L".appxbundle", L".msix", L".msixbundle", L".diagcab", L".gadget",
      L".sct", L".shb", L".shs", L".xbap", L".website", L".chm"};
  for (const wchar_t *t : kTypes)
    if (_wcsicmp(ext, t) == 0) return true;
  return false;
}

// ---- http ----

// What a worker thread shares with the main thread. The request fields are
// written before the worker starts and only read afterwards.
struct HttpIo {
  std::string method, url, headers, body;
  uint32_t timeout_ms = 0;
  size_t max_bytes = 0;
  tureen::safety::Mutex mu;
  HINTERNET req TUREEN_GUARDED_BY(mu) = nullptr;
  const char *stop TUREEN_GUARDED_BY(mu) = nullptr;  // why the main thread stopped it
};

// The main-thread record of a request; `done` runs at most once, when the
// record is taken out of g_http.
struct HttpJob {
  std::shared_ptr<HttpIo> io;
  tureen_http_done done = nullptr;
  void *ctx = nullptr;
  uint64_t timer = 0;
};
using HttpId = tureen::pal_win::JobRegistry<HttpJob>::Id;

// Requests by handle; the handle value is the public request id. Workers are
// joined when their result arrives or at shutdown, never detached.
tureen::pal_win::JobRegistry<HttpJob> g_http;
HINTERNET g_session = nullptr;  // closed at shutdown, after every worker ended

HINTERNET http_session() {
  if (g_session) return g_session;
  g_session = WinHttpOpen(L"Tureen/0.6", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME,
                          WINHTTP_NO_PROXY_BYPASS, 0);
  if (!g_session)
    g_session = WinHttpOpen(L"Tureen/0.6", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, WINHTTP_NO_PROXY_NAME,
                            WINHTTP_NO_PROXY_BYPASS, 0);
  if (!g_session) return nullptr;
  DWORD protocols = WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_2 | WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_3;
  if (!WinHttpSetOption(g_session, WINHTTP_OPTION_SECURE_PROTOCOLS, &protocols, sizeof protocols)) {
    protocols = WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_2;  // before Windows 11 / Server 2022
    WinHttpSetOption(g_session, WINHTTP_OPTION_SECURE_PROTOCOLS, &protocols, sizeof protocols);
  }
  return g_session;
}

// Tells the worker to stop. Closing the request handle ends a blocking
// WinHTTP call on the worker.
void http_abort(HttpIo &io, const char *why) {
  tureen::safety::MutexLock lock(io.mu);
  io.stop = why;
  if (io.req) WinHttpCloseHandle(io.req);
  io.req = nullptr;
}

// Ends a request on the main thread with a record already taken from g_http.
void http_finish(std::unique_ptr<HttpJob> j, tureen_status st, int status, const std::string &headers,
                 const std::string &body, const char *error) {
  if (j->timer) tureen_pal_timer_cancel(j->timer);
  j->done(j->ctx, st, status, headers.c_str(), reinterpret_cast<const uint8_t *>(body.data()), body.size(), error);
}

// Stops a running request from the main thread; a stale handle does nothing.
void http_stop(HttpId id, const char *why) {
  std::unique_ptr<HttpJob> j = g_http.take(id);
  if (!j) return;
  http_abort(*j->io, why);
  http_finish(std::move(j), TUREEN_ERROR, 0, {}, {}, why);
}

std::string win_error(const char *what, DWORD e) {
  if (e == ERROR_WINHTTP_TIMEOUT) return "timed out";
  if (e == ERROR_WINHTTP_SECURE_FAILURE) return std::string(what) + ": TLS certificate or protocol error";
  return std::string(what) + " failed (WinHTTP error " + std::to_string(e) + ")";
}

// Runs on its own thread. It touches only `j` (shared with the record) and
// `session` (closed only after every worker was joined), and reports back by
// handle value: the record may be gone by then.
void http_worker(std::shared_ptr<HttpIo> shared, HINTERNET session, uint64_t id) {
  HttpIo *j = shared.get();  // kept alive by `shared` until the thread ends
  int status = 0;
  std::string headers, body, error;
  tureen_status st = TUREEN_ERROR;
  HINTERNET connect = nullptr, req = nullptr;
  bool stored = false;  // req handed to j->req
  auto fail = [&](const char *what) { error = win_error(what, GetLastError()); };
  do {
    std::wstring url = widen(j->url);
    URL_COMPONENTS uc{};
    uc.dwStructSize = sizeof uc;
    uc.dwHostNameLength = uc.dwUrlPathLength = uc.dwExtraInfoLength = static_cast<DWORD>(-1);
    if (!WinHttpCrackUrl(url.c_str(), 0, 0, &uc) || !uc.lpszHostName || !uc.dwHostNameLength) {
      error = "invalid URL";
      break;
    }
    std::wstring host(uc.lpszHostName, uc.dwHostNameLength);
    std::wstring path = uc.lpszUrlPath ? std::wstring(uc.lpszUrlPath, uc.dwUrlPathLength) : L"/";
    if (uc.lpszExtraInfo) path.append(uc.lpszExtraInfo, uc.dwExtraInfoLength);
    if (path.empty()) path = L"/";
    connect = WinHttpConnect(session, host.c_str(), uc.nPort, 0);
    if (!connect) {
      fail("connect");
      break;
    }
    req = WinHttpOpenRequest(connect, widen(j->method).c_str(), path.c_str(), nullptr, WINHTTP_NO_REFERER,
                             WINHTTP_DEFAULT_ACCEPT_TYPES, uc.nScheme == INTERNET_SCHEME_HTTPS ? WINHTTP_FLAG_SECURE : 0);
    if (!req) {
      fail("request");
      break;
    }
    {
      tureen::safety::MutexLock lock(j->mu);
      if (j->stop) break;
      j->req = req;
      stored = true;
    }
    DWORD never = WINHTTP_OPTION_REDIRECT_POLICY_NEVER;
    DWORD features = WINHTTP_DISABLE_COOKIES | WINHTTP_DISABLE_AUTHENTICATION;
    DWORD logon = WINHTTP_AUTOLOGON_SECURITY_LEVEL_HIGH;
    if (!WinHttpSetOption(req, WINHTTP_OPTION_REDIRECT_POLICY, &never, sizeof never) ||
        !WinHttpSetOption(req, WINHTTP_OPTION_DISABLE_FEATURE, &features, sizeof features)) {
      fail("request options");
      break;
    }
    WinHttpSetOption(req, WINHTTP_OPTION_AUTOLOGON_POLICY, &logon, sizeof logon);
    if (j->timeout_ms) {
      int t = j->timeout_ms > 0x7fffffffu ? 0x7fffffff : static_cast<int>(j->timeout_ms);
      WinHttpSetTimeouts(req, t, t, t, t);
    }
    std::string hdr;
    bool has_type = false;
    for (size_t pos = 0; pos < j->headers.size();) {
      size_t end = j->headers.find('\n', pos);
      if (end == std::string::npos) end = j->headers.size();
      std::string line = j->headers.substr(pos, end - pos);
      pos = end + 1;
      if (line.empty() || line.find('\r') != std::string::npos) continue;
      if (starts_ci(line, "content-type:")) has_type = true;
      hdr += line + "\r\n";
    }
    if (!j->body.empty() && !has_type) hdr += "Content-Type: text/plain;charset=utf-8\r\n";
    std::wstring whdr = widen(hdr);
    DWORD blen = static_cast<DWORD>(j->body.size());
    if (!WinHttpSendRequest(req, whdr.empty() ? WINHTTP_NO_ADDITIONAL_HEADERS : whdr.c_str(),
                            whdr.empty() ? 0 : static_cast<DWORD>(-1L),
                            blen ? static_cast<LPVOID>(j->body.data()) : WINHTTP_NO_REQUEST_DATA, blen, blen, 0) ||
        !WinHttpReceiveResponse(req, nullptr)) {
      fail("request");
      break;
    }
    DWORD code = 0, size = sizeof code;
    if (!WinHttpQueryHeaders(req, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX,
                             &code, &size, WINHTTP_NO_HEADER_INDEX)) {
      fail("response");
      break;
    }
    status = static_cast<int>(code);
    size = 0;
    WinHttpQueryHeaders(req, WINHTTP_QUERY_RAW_HEADERS_CRLF, WINHTTP_HEADER_NAME_BY_INDEX, WINHTTP_NO_OUTPUT_BUFFER,
                        &size, WINHTTP_NO_HEADER_INDEX);
    if (size) {
      std::wstring raw(size / sizeof(wchar_t) + 1, L'\0');
      if (WinHttpQueryHeaders(req, WINHTTP_QUERY_RAW_HEADERS_CRLF, WINHTTP_HEADER_NAME_BY_INDEX, &raw[0], &size,
                              WINHTTP_NO_HEADER_INDEX)) {
        std::string all = narrow(raw.c_str());
        bool first = true;  // the status line
        for (size_t pos = 0; pos < all.size();) {
          size_t end = all.find("\r\n", pos);
          if (end == std::string::npos) end = all.size();
          std::string line = all.substr(pos, end - pos);
          pos = end + 2;
          if (first) {
            first = false;
            continue;
          }
          if (!line.empty()) headers += line + "\n";
        }
      }
    }
    char buf[65536];
    bool too_big = false, read_ok = true;
    for (;;) {
      DWORD got = 0;
      if (!WinHttpReadData(req, buf, sizeof buf, &got)) {
        fail("read");
        read_ok = false;
        break;
      }
      if (!got) break;
      if (body.size() > j->max_bytes || got > j->max_bytes - body.size()) {
        too_big = true;
        break;
      }
      body.append(buf, got);
    }
    if (too_big) {
      error = "the response is larger than maxBytes";
      break;
    }
    if (read_ok) st = TUREEN_OK;
  } while (false);
  {
    tureen::safety::MutexLock lock(j->mu);
    // The main thread closes the stored handle when it stops the request.
    if (j->req) {
      WinHttpCloseHandle(j->req);
    } else if (req && !stored) {
      WinHttpCloseHandle(req);
    }
    j->req = nullptr;
  }
  if (st != TUREEN_OK && error.empty()) error = "request failed";
  if (connect) WinHttpCloseHandle(connect);
  // If the loop has ended the post fails and shutdown joins this thread.
  tureen_win_post([id, st, status, headers, body, error] {
    HttpId h = HttpId::from_value(id);
    if (std::unique_ptr<HttpJob> job = g_http.take(h))
      http_finish(std::move(job), st, status, headers, body, st == TUREEN_OK ? nullptr : error.c_str());
    g_http.reap(h);  // the worker has nothing left to do: join it
  });
}

}  // namespace

// ---- hooks from pal_win.cpp (pal_win_internal.h) ----

const wchar_t kTureenDropMessage[] = L"tureen-drop";

// Files dropped on the page: the paths travel as File objects. The page can
// also send File objects the user picked in an <input type=file>; they are
// files the user chose too, and the core filters every path by fs:read.
// Drag phases reach the host through the same channel with a position only:
// the DOM hides file names until the drop.
const wchar_t kTureenDropScript[] = LR"js((() => {
  "use strict";
  const wv = window.chrome && window.chrome.webview;
  if (!wv || typeof wv.postMessageWithAdditionalObjects !== "function" || window !== window.top) return;
  const post = wv.postMessageWithAdditionalObjects.bind(wv);
  const send = (text) => {
    const result = wv.postMessage(text);
    if (result && typeof result.catch === "function") result.catch(() => {});
  };
  const files = (e) => e.dataTransfer && Array.prototype.indexOf.call(e.dataTransfer.types, "Files") >= 0;
  const phase = (name, e) =>
    send("tureen-drag:" + name + ":" + Math.round(e.clientX * devicePixelRatio) + ":" +
         Math.round(e.clientY * devicePixelRatio));
  let depth = 0;
  window.addEventListener("dragenter", (e) => {
    if (!files(e)) return;
    e.preventDefault();
    if (depth++ === 0) phase("enter", e);
  });
  window.addEventListener("dragover", (e) => {
    if (!files(e)) return;
    e.preventDefault();
    phase("over", e);
  });
  window.addEventListener("dragleave", (e) => {
    if (!files(e) || depth === 0) return;
    if (--depth === 0) phase("leave", e);
  });
  window.addEventListener("drop", (e) => {
    if (!files(e)) return;
    e.preventDefault();
    depth = 0;
    if (e.dataTransfer.files.length) post("tureen-drop", e.dataTransfer.files);
  });
})();)js";

void tureen_win_modules_init(HINSTANCE inst) {
  WNDCLASSW c{};
  c.lpfnWndProc = aux_proc;
  c.hInstance = inst;
  c.lpszClassName = L"TureenTray";
  RegisterClassW(&c);
  // A hidden top-level window: message-only windows miss TaskbarCreated.
  g_aux = CreateWindowExW(WS_EX_TOOLWINDOW, L"TureenTray", L"", WS_POPUP, 0, 0, 0, 0, nullptr, nullptr, inst, nullptr);
  g_taskbar_created = RegisterWindowMessageW(L"TaskbarCreated");
}

void tureen_win_modules_shutdown() {
  // Pending requests end without their callback, as when the loop stopped
  // before their result arrived. Closing each request handle unblocks its
  // worker; then every worker is joined.
  g_http.shutdown([](HttpJob &j) {
    if (j.timer) tureen_pal_timer_cancel(j.timer);
    http_abort(*j.io, "shutting down");
  });
  if (g_session) WinHttpCloseHandle(g_session);
  g_session = nullptr;
}

void tureen_win_window_closing(tureen_window *w) {
  while (!w->pending.empty()) {
    auto close = **w->pending.begin();  // the callback detaches and destroys the registered copy
    close();
  }
}

void tureen_win_window_destroyed(tureen_window *w) {
  w->menu = nullptr;  // DestroyWindow destroyed it
  w->commands.clear();
  w->accels.clear();
  w->mnemonics.clear();
}

bool tureen_win_menu_command(tureen_window *w, UINT id) {
  auto it = w->commands.find(id);
  if (it == w->commands.end()) return false;
  if (!it->second.role.empty()) {
    std::string role = it->second.role;  // the handler may replace the menu
    win_run_role(w, role);
    return true;
  }
  std::string picked = it->second.id;  // the handler may replace the menu
  if (it->second.check && w->menu) {
    UINT state = GetMenuState(w->menu, id, MF_BYCOMMAND);
    CheckMenuItem(w->menu, id, MF_BYCOMMAND | ((state & MF_CHECKED) ? MF_UNCHECKED : MF_CHECKED));
  }
  if (g_mcb.on_menu) g_mcb.on_menu(g_mcb.ctx, w, picked.c_str());
  return true;
}

bool tureen_win_key(tureen_window *w, UINT vk, bool system_key, bool from_webview) {
  if (!w->menu) return false;
  bool ctrl = GetKeyState(VK_CONTROL) < 0, shift = GetKeyState(VK_SHIFT) < 0, alt = GetKeyState(VK_MENU) < 0;
  bool win = GetKeyState(VK_LWIN) < 0 || GetKeyState(VK_RWIN) < 0;
  for (const tureen_win_accel &a : w->accels) {
    if (a.vk != vk || a.ctrl != ctrl || a.shift != shift || a.alt != alt || a.win != win) continue;
    UINT state = GetMenuState(w->menu, a.command, MF_BYCOMMAND);
    if (state == static_cast<UINT>(-1) || (state & (MF_GRAYED | MF_DISABLED))) return false;
    return tureen_win_menu_command(w, a.command);
  }
  // Alt+letter opens the menu bar, as it does when the host window has the focus.
  if (from_webview && system_key && alt && !ctrl && !win && vk >= 'A' && vk <= 'Z' &&
      w->mnemonics.find(static_cast<wchar_t>(vk - 'A' + 'a')) != std::wstring::npos) {
    PostMessageW(w->hwnd, WM_SYSCOMMAND, SC_KEYMENU, static_cast<LPARAM>(vk - 'A' + 'a'));
    return true;
  }
  return false;
}

void tureen_win_drop(tureen_window *w, ICoreWebView2WebMessageReceivedEventArgs *args) {
  if (!w->drop_enabled || !g_mcb.on_drop) return;
  ICoreWebView2WebMessageReceivedEventArgs2 *a2 = nullptr;
  ICoreWebView2ObjectCollectionView *objs = nullptr;
  if (FAILED(args->QueryInterface(IID_ICoreWebView2WebMessageReceivedEventArgs2, reinterpret_cast<void **>(&a2))) ||
      !a2)
    return;
  std::vector<std::string> paths;
  UINT32 count = 0;
  if (SUCCEEDED(a2->get_AdditionalObjects(&objs)) && objs && SUCCEEDED(objs->get_Count(&count))) {
    for (UINT32 i = 0; i < count && paths.size() < 4096; i++) {
      IUnknown *obj = nullptr;
      ICoreWebView2File *file = nullptr;
      if (SUCCEEDED(objs->GetValueAtIndex(i, &obj)) && obj &&
          SUCCEEDED(obj->QueryInterface(IID_ICoreWebView2File, reinterpret_cast<void **>(&file))) && file) {
        LPWSTR p = nullptr;
        if (SUCCEEDED(file->get_Path(&p)) && p && *p) paths.push_back(narrow(p));
        CoTaskMemFree(p);
        file->Release();
      }
      if (obj) obj->Release();
    }
  }
  if (objs) objs->Release();
  a2->Release();
  std::vector<const char *> ptrs;
  for (const auto &s : paths) ptrs.push_back(s.c_str());
  if (!ptrs.empty()) g_mcb.on_drop(g_mcb.ctx, w, ptrs.data(), ptrs.size());
}

// "tureen-drag:<phase>:<x>:<y>" from kTureenDropScript. The DOM reports no
// file names before the drop, so the phases carry a position only.
void tureen_win_drag(tureen_window *w, const std::string &message) {
  if (!w->drop_enabled) return;
  size_t a = message.find(':'), b = message.find(':', a + 1), c = message.find(':', b + 1);
  if (a == std::string::npos || b == std::string::npos || c == std::string::npos) return;
  std::string name = message.substr(a + 1, b - a - 1);
  char *end = nullptr;
  long x = std::strtol(message.c_str() + b + 1, &end, 10);
  if (!end || *end != ':') return;
  long y = std::strtol(end + 1, &end, 10);
  if (!end || *end != '\0') return;
  if (x < -100000 || x > 100000 || y < -100000 || y > 100000) return;
  auto cb = name == "enter" ? g_mcb.on_drag_enter : name == "over" ? g_mcb.on_drag_over
            : name == "leave" ? g_mcb.on_drag_leave
                              : nullptr;
  if (!cb) return;
  cb(g_mcb.ctx, w, nullptr, 0, 1, static_cast<int>(x), static_cast<int>(y));
}

extern "C" {

void tureen_pal_set_module_callbacks(const tureen_pal_module_callbacks *cb) {
  g_mcb = cb ? *cb : tureen_pal_module_callbacks{};
}

// ---- dialogs ----

tureen_status tureen_pal_dialog_file(tureen_window *w, const tureen_file_dialog *d, tureen_file_dialog_done done,
                                     void *ctx) {
  if (!tureen_win_known(w) || !d || !done) return TUREEN_INVALID_ARGUMENT;
  struct FileDialog {
    IFileDialog *dlg = nullptr;
    ~FileDialog() { if (dlg) dlg->Release(); }
    tureen_window *w = nullptr;
    tureen_file_dialog_done done = nullptr;
    void *ctx = nullptr;
    bool open = false, finished = false;
    Pending pending;
    std::vector<std::wstring> names, specs;
    std::vector<COMDLG_FILTERSPEC> filters;
    void finish(tureen_status st, const std::vector<std::string> &paths) {
      if (finished) return;
      finished = true;
      pending.detach();
      std::vector<const char *> p;
      for (const auto &s : paths) p.push_back(s.c_str());
      done(ctx, st, p.data(), p.size());
    }
  };
  bool save = d->mode == TUREEN_DIALOG_SAVE;
  auto fd = std::make_shared<FileDialog>();
  fd->w = w;
  fd->done = done;
  fd->ctx = ctx;
  fd->open = !save;
  HRESULT hr = CoCreateInstance(save ? CLSID_FileSaveDialog : CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER,
                                __uuidof(IFileDialog), reinterpret_cast<void **>(&fd->dlg));
  if (FAILED(hr) || !fd->dlg) {
    return TUREEN_ERROR;
  }
  FILEOPENDIALOGOPTIONS opts = 0;
  fd->dlg->GetOptions(&opts);
  opts |= FOS_FORCEFILESYSTEM | FOS_NOCHANGEDIR | FOS_PATHMUSTEXIST;
  if (d->mode == TUREEN_DIALOG_OPEN_FILE) opts |= FOS_FILEMUSTEXIST;
  if (d->mode == TUREEN_DIALOG_OPEN_FILE && d->multiple) opts |= FOS_ALLOWMULTISELECT;
  if (d->mode == TUREEN_DIALOG_OPEN_FOLDER) opts |= FOS_PICKFOLDERS;
  if (save) opts |= FOS_OVERWRITEPROMPT;
  fd->dlg->SetOptions(opts);
  if (d->title) fd->dlg->SetTitle(widen(d->title).c_str());
  if (d->default_path) {
    IShellItem *folder = nullptr;
    if (SUCCEEDED(SHCreateItemFromParsingName(widen(d->default_path).c_str(), nullptr, __uuidof(IShellItem),
                                              reinterpret_cast<void **>(&folder))) &&
        folder) {
      fd->dlg->SetFolder(folder);
      folder->Release();
    }
  }
  if (save && d->default_name) fd->dlg->SetFileName(widen(d->default_name).c_str());
  if (d->mode != TUREEN_DIALOG_OPEN_FOLDER && d->filter_count) {
    for (size_t i = 0; i < d->filter_count; i++) {
      std::wstring spec;
      for (size_t k = 0; k < d->filters[i].count; k++)
        spec += (k ? L";*." : L"*.") + widen(d->filters[i].extensions[k]);
      fd->names.push_back(widen(d->filters[i].name ? d->filters[i].name : ""));
      fd->specs.push_back(spec.empty() ? L"*.*" : spec);
    }
    for (size_t i = 0; i < fd->names.size(); i++) fd->filters.push_back({fd->names[i].c_str(), fd->specs[i].c_str()});
    fd->dlg->SetFileTypes(static_cast<UINT>(fd->filters.size()), fd->filters.data());
  }
  fd->pending.attach(w, [weak = std::weak_ptr<FileDialog>(fd)] {
    auto fd = weak.lock();
    if (!fd) return;
    fd->finish(TUREEN_ERROR, {});
    fd->dlg->Close(HRESULT_FROM_WIN32(ERROR_CANCELLED));  // ends Show if it runs
  });
  // Show runs a modal loop: start it from the message loop, not inside the call.
  bool posted = tureen_win_post([fd] {
    std::vector<std::string> paths;
    HRESULT r = fd->finished ? E_ABORT : fd->dlg->Show(fd->w->hwnd);
    if (!fd->finished) {
      if (SUCCEEDED(r)) {
        auto add = [&paths](IShellItem *item) {
          LPWSTR p = nullptr;
          if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &p)) && p) paths.push_back(narrow(p));
          CoTaskMemFree(p);
        };
        IFileOpenDialog *od = nullptr;
        if (fd->open && SUCCEEDED(fd->dlg->QueryInterface(__uuidof(IFileOpenDialog), reinterpret_cast<void **>(&od))) &&
            od) {
          IShellItemArray *items = nullptr;
          DWORD n = 0;
          if (SUCCEEDED(od->GetResults(&items)) && items && SUCCEEDED(items->GetCount(&n)))
            for (DWORD i = 0; i < n; i++) {
              IShellItem *item = nullptr;
              if (SUCCEEDED(items->GetItemAt(i, &item)) && item) {
                add(item);
                item->Release();
              }
            }
          if (items) items->Release();
          od->Release();
        } else {
          IShellItem *item = nullptr;
          if (SUCCEEDED(fd->dlg->GetResult(&item)) && item) {
            add(item);
            item->Release();
          }
        }
        fd->finish(TUREEN_OK, paths);
      } else {
        fd->finish(r == HRESULT_FROM_WIN32(ERROR_CANCELLED) ? TUREEN_OK : TUREEN_ERROR, {});
      }
    }
  });
  if (!posted) {
    fd->pending.detach();
    return TUREEN_ERROR;
  }
  return TUREEN_OK;
}

tureen_status tureen_pal_dialog_message(tureen_window *w, const char *title, const char *message,
                                        tureen_message_kind kind, int confirm, tureen_message_done done, void *ctx) {
  if (!tureen_win_known(w) || !message || !done) return TUREEN_INVALID_ARGUMENT;
  struct MessageDialog {
    tureen_window *w;
    std::wstring title, text;
    UINT flags;
    tureen_message_done done;
    void *ctx;
    Pending pending;
    bool finished = false;
    void finish(tureen_status st, int answer) {
      if (finished) return;
      finished = true;
      pending.detach();
      done(ctx, st, answer);
    }
  };
  UINT icon = kind == TUREEN_MESSAGE_ERROR     ? MB_ICONERROR
              : kind == TUREEN_MESSAGE_WARNING ? MB_ICONWARNING
              : confirm                        ? MB_ICONQUESTION
                                               : MB_ICONINFORMATION;
  std::wstring t;
  if (title) {
    t = widen(title);
  } else {
    wchar_t buf[256] = {0};
    GetWindowTextW(w->hwnd, buf, 256);
    t = buf;
  }
  // OK and Cancel, as window.confirm: Esc and the close button answer no
  // (a MB_YESNO box ignores both).
  auto md = std::make_shared<MessageDialog>();
  md->w = w;
  md->title = std::move(t);
  md->text = widen(message);
  md->flags = (confirm ? MB_OKCANCEL : MB_OK) | icon | MB_SETFOREGROUND;
  md->done = done;
  md->ctx = ctx;
  md->pending.attach(w, [weak = std::weak_ptr<MessageDialog>(md)] {
    if (auto active = weak.lock()) active->finish(TUREEN_ERROR, 0);
  });
  bool posted = tureen_win_post([md] {
    int r = md->finished ? 0 : MessageBoxW(md->w->hwnd, md->text.c_str(), md->title.c_str(), md->flags);
    md->finish(TUREEN_OK, r == IDOK || r == IDYES ? 1 : 0);
  });
  if (!posted) {
    md->pending.detach();
    return TUREEN_ERROR;
  }
  return TUREEN_OK;
}

// ---- clipboard ----

tureen_status tureen_pal_clipboard_read(tureen_clip_kind kind, tureen_clip_done done, void *ctx) {
  if (!done) return TUREEN_INVALID_ARGUMENT;
  if (!g_aux) return TUREEN_ERROR;
  std::string data;
  bool ok = read_clipboard(kind, data);
  bool posted = tureen_win_post([done, ctx, ok, data] {
    done(ctx, ok ? TUREEN_OK : TUREEN_ERROR, reinterpret_cast<const uint8_t *>(data.data()), data.size());
  });
  return posted ? TUREEN_OK : TUREEN_ERROR;
}

tureen_status tureen_pal_clipboard_write(tureen_clip_kind kind, const uint8_t *data, size_t len, const char *alt) {
  if (!data && len) return TUREEN_INVALID_ARGUMENT;
  if (len > (64u << 20)) return TUREEN_INVALID_ARGUMENT;
  if (!g_aux) return TUREEN_ERROR;
  std::string bytes(reinterpret_cast<const char *>(data ? data : reinterpret_cast<const uint8_t *>("")), len);
  if (!open_clipboard()) return TUREEN_ERROR;
  bool ok = EmptyClipboard() != 0;
  if (ok && kind == TUREEN_CLIP_TEXT) ok = set_text(bytes);
  if (ok && kind == TUREEN_CLIP_HTML) {
    std::optional<std::string> cf = tureen::pal_win::cf_html(bytes);
    if (cf) cf->push_back('\0');  // the format is a null-terminated string
    ok = cf && set_bytes<char>(html_format(), tureen::safety::Span<const char>(*cf)) && set_text(alt ? alt : "");
  }
  if (ok && kind == TUREEN_CLIP_PNG) ok = set_bytes<char>(png_format(), tureen::safety::Span<const char>(bytes));
  CloseClipboard();
  return ok ? TUREEN_OK : TUREEN_ERROR;
}

// ---- shell ----

tureen_status tureen_pal_open_uri(const char *uri) {
  if (!uri || !*uri) return TUREEN_INVALID_ARGUMENT;
  std::string u = uri;
  std::wstring target = widen(u);
  if (starts_ci(u, "file:")) {
    // Local files only: a UNC path would send the user's credentials to the host.
    wchar_t path[MAX_PATH * 4];
    DWORD n = MAX_PATH * 4;
    if (!starts_ci(u, "file:///") || FAILED(PathCreateFromUrlW(target.c_str(), path, &n, 0)) ||
        PathIsUNCW(path) || PathIsRelativeW(path))
      return TUREEN_INVALID_ARGUMENT;
    DWORD attrs = GetFileAttributesW(path);
    if (attrs == INVALID_FILE_ATTRIBUTES) return TUREEN_ERROR;
    if (!(attrs & FILE_ATTRIBUTE_DIRECTORY) && executable_type(path)) return TUREEN_INVALID_ARGUMENT;
    target = path;
  } else if (!starts_ci(u, "http://") && !starts_ci(u, "https://") && !starts_ci(u, "mailto:")) {
    return TUREEN_INVALID_ARGUMENT;
  }
  SHELLEXECUTEINFOW sei{};
  sei.cbSize = sizeof sei;
  sei.fMask = SEE_MASK_NOASYNC | SEE_MASK_FLAG_NO_UI;
  sei.lpVerb = L"open";
  sei.lpFile = target.c_str();
  sei.nShow = SW_SHOWNORMAL;
  return ShellExecuteExW(&sei) ? TUREEN_OK : TUREEN_ERROR;
}

tureen_status tureen_pal_open_path(const char *path) {
  if (!path || !*path) return TUREEN_INVALID_ARGUMENT;
  std::wstring target = widen(path);
  if (PathIsUNCW(target.c_str()) || PathIsRelativeW(target.c_str())) return TUREEN_INVALID_ARGUMENT;
  DWORD attrs = GetFileAttributesW(target.c_str());
  if (attrs == INVALID_FILE_ATTRIBUTES) return TUREEN_ERROR;
  // Same rule as a file URL through shell.open: documents and folders only.
  if (!(attrs & FILE_ATTRIBUTE_DIRECTORY) && executable_type(target.c_str())) return TUREEN_INVALID_ARGUMENT;
  SHELLEXECUTEINFOW sei{};
  sei.cbSize = sizeof sei;
  sei.fMask = SEE_MASK_NOASYNC | SEE_MASK_FLAG_NO_UI;
  sei.lpVerb = L"open";
  sei.lpFile = target.c_str();
  sei.nShow = SW_SHOWNORMAL;
  return ShellExecuteExW(&sei) ? TUREEN_OK : TUREEN_ERROR;
}

tureen_status tureen_pal_reveal_path(const char *path) {
  if (!path || !*path) return TUREEN_INVALID_ARGUMENT;
  std::wstring target = widen(path);
  if (PathIsUNCW(target.c_str()) || PathIsRelativeW(target.c_str())) return TUREEN_INVALID_ARGUMENT;
  if (GetFileAttributesW(target.c_str()) == INVALID_FILE_ATTRIBUTES) return TUREEN_ERROR;
  PIDLIST_ABSOLUTE pidl = nullptr;
  SFGAOF attrs = 0;
  if (FAILED(SHParseDisplayName(target.c_str(), nullptr, &pidl, 0, &attrs)) || !pidl) return TUREEN_ERROR;
  HRESULT hr = SHOpenFolderAndSelectItems(pidl, 0, nullptr, 0);
  CoTaskMemFree(pidl);
  return SUCCEEDED(hr) ? TUREEN_OK : TUREEN_ERROR;
}

tureen_status tureen_pal_accent_color(char *out, size_t len) {
  if (!out || len < 8) return TUREEN_INVALID_ARGUMENT;
  // UISettings reports the same value. This build has no C++/WinRT (the
  // mingw toolchain), so read the DWM accent value it mirrors: 0xAABBGGRR.
  DWORD value = 0, size = sizeof value, type = 0;
  if (RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\DWM", L"AccentColor", RRF_RT_REG_DWORD, &type,
                   &value, &size) != ERROR_SUCCESS)
    return TUREEN_UNSUPPORTED;
  int r = static_cast<int>(value & 0xFF), g = static_cast<int>((value >> 8) & 0xFF),
      b = static_cast<int>((value >> 16) & 0xFF);
  std::snprintf(out, len, "#%02X%02X%02X", r, g, b);
  return TUREEN_OK;
}

// ---- notifications ----

int tureen_pal_notification_state(void) { return g_aux && shell_tray_present() ? 1 : -1; }

tureen_status tureen_pal_notification_show(const char *title, const char *body, uint64_t *id) {
  if (!title || !id) return TUREEN_INVALID_ARGUMENT;
  if (!g_aux || !shell_tray_present()) return TUREEN_UNSUPPORTED;
  NOTIFYICONDATAW n{};
  n.cbSize = sizeof n;
  n.hWnd = g_aux;
  n.uID = kNoteIcon;
  n.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP | NIF_INFO;
  n.uCallbackMessage = WM_TUREEN_TRAY;
  n.hIcon = app_icon();
  copy_field(n.szTip, widen(title));
  copy_field(n.szInfoTitle, widen(title));
  copy_field(n.szInfo, widen(body && *body ? body : " "));  // an empty text hides the balloon
  n.dwInfoFlags = NIIF_INFO;
  bool added = g_note_added;
  if (!Shell_NotifyIconW(added ? NIM_MODIFY : NIM_ADD, &n)) {
    if (!added) return TUREEN_ERROR;
    g_note_added = false;  // Explorer restarted meanwhile
    if (!Shell_NotifyIconW(NIM_ADD, &n)) return TUREEN_ERROR;
  }
  if (!g_note_added) {
    n.uVersion = NOTIFYICON_VERSION_4;
    Shell_NotifyIconW(NIM_SETVERSION, &n);
    g_note_added = true;
  }
  g_note_current = g_next_note++;
  *id = g_note_current;
  return TUREEN_OK;
}

// ---- menus ----

tureen_status tureen_pal_window_set_menu(tureen_window *w, const tureen_menu_item *items, size_t count) {
  if (!tureen_win_known(w) || (!items && count)) return TUREEN_INVALID_ARGUMENT;
  HMENU old = w->menu;
  w->commands.clear();
  w->accels.clear();
  w->mnemonics.clear();
  HMENU bar = nullptr;
  if (count) {
    bar = CreateMenu();
    UINT next = 1;
    fill_menu(bar, items, count, w, w->commands, &w->accels, next, &w->mnemonics);
  }
  w->menu = bar;
  SetMenu(w->hwnd, bar);  // the client area changes: WM_SIZE resizes the WebView
  if (old) DestroyMenu(old);
  DrawMenuBar(w->hwnd);
  return TUREEN_OK;
}

tureen_status tureen_pal_window_popup_menu(tureen_window *w, const tureen_menu_item *items, size_t count,
                                           tureen_popup_done done, void *ctx) {
  if (!tureen_win_known(w) || !items || !count || !done) return TUREEN_INVALID_ARGUMENT;
  struct Popup {
    tureen_window *w;
    HMENU menu = nullptr;
    ~Popup() { if (menu) DestroyMenu(menu); }
    std::map<UINT, tureen_win_command> cmds;
    tureen_popup_done done;
    void *ctx;
    Pending pending;
    bool finished = false;
    void finish(tureen_status st, const std::string &id) {
      if (finished) return;
      finished = true;
      pending.detach();
      done(ctx, st, id.c_str());
    }
  };
  auto p = std::make_shared<Popup>();
  p->w = w;
  p->menu = CreatePopupMenu();
  if (!p->menu) return TUREEN_ERROR;
  p->done = done;
  p->ctx = ctx;
  UINT next = 1;
  fill_menu(p->menu, items, count, w, p->cmds, nullptr, next, nullptr);
  p->pending.attach(w, [weak = std::weak_ptr<Popup>(p)] {
    auto p = weak.lock();
    if (!p) return;
    p->finish(TUREEN_ERROR, "");
    EndMenu();  // ends TrackPopupMenuEx if it runs
  });
  bool posted = tureen_win_post([p] {
    if (!p->finished) {
      POINT pt{};
      GetCursorPos(&pt);
      UINT cmd = track_menu(p->menu, p->w->hwnd, pt.x, pt.y);
      auto it = p->cmds.find(cmd);
      std::string role = it == p->cmds.end() ? std::string() : it->second.role;
      p->finish(TUREEN_OK, it == p->cmds.end() ? std::string() : it->second.id);
      if (!role.empty()) win_run_role(p->w, role);  // after finish: close may fail the pending call
    }
  });
  if (!posted) {
    p->pending.detach();
    return TUREEN_ERROR;
  }
  return TUREEN_OK;
}

// ---- drag and drop ----

tureen_status tureen_pal_window_set_drop(tureen_window *w, int enabled) {
  if (!tureen_win_known(w)) return TUREEN_INVALID_ARGUMENT;
  w->drop_enabled = enabled != 0;
  return TUREEN_OK;
}

// ---- tray ----

static void copy_tray_items(const tureen_menu_item *items, size_t count, std::vector<TrayItem> &out) {
  for (size_t i = 0; i < count; i++) {
    TrayItem t;
    t.id = items[i].id ? items[i].id : "";
    t.label = items[i].label ? items[i].label : "";
    t.enabled = items[i].enabled != 0;
    t.checked = items[i].checked;
    if (items[i].count) copy_tray_items(items[i].items, items[i].count, t.children);
    out.push_back(std::move(t));
  }
}

tureen_status tureen_pal_tray_set(const char *tooltip, const uint8_t *png, size_t png_len,
                                  const tureen_menu_item *items, size_t count) {
  if (!items && count) return TUREEN_INVALID_ARGUMENT;
  if (!g_aux || !shell_tray_present()) return TUREEN_UNSUPPORTED;
  HICON icon = nullptr;
  if (png && png_len) {
    // Icon resources may hold PNG images (Windows Vista and later).
    std::vector<BYTE> bits(png, png + png_len);
    icon = CreateIconFromResourceEx(bits.data(), static_cast<DWORD>(bits.size()), TRUE, 0x00030000, 0, 0,
                                    LR_DEFAULTCOLOR);
    if (!icon) return TUREEN_INVALID_ARGUMENT;
  }
  bool fresh = !g_tray;
  if (fresh) g_tray = std::make_unique<Tray>();
  if (icon) {
    if (g_tray->icon) DestroyIcon(g_tray->icon);
    g_tray->icon = icon;
  }
  g_tray->tooltip = widen(tooltip ? tooltip : "");
  g_tray->items.clear();
  copy_tray_items(items, count, g_tray->items);
  bool ok = tray_apply(!g_tray->added);
  if (!ok && g_tray->added) ok = tray_apply(true);  // Explorer restarted meanwhile
  g_tray->added = ok;
  if (!ok && fresh) {
    g_tray.reset();
  }
  return ok ? TUREEN_OK : TUREEN_ERROR;
}

tureen_status tureen_pal_tray_remove(void) {
  if (!g_tray) return TUREEN_OK;
  NOTIFYICONDATAW n{};
  n.cbSize = sizeof n;
  n.hWnd = g_aux;
  n.uID = kTrayIcon;
  Shell_NotifyIconW(NIM_DELETE, &n);
  g_tray.reset();
  return TUREEN_OK;
}

// ---- http ----

uint64_t tureen_pal_http_request(const tureen_http_request *r, tureen_http_done done, void *ctx) {
  if (!r || !r->url || !r->method || !done) return 0;
  HINTERNET session = http_session();
  if (!session) return 0;
  auto io = std::make_shared<HttpIo>();
  io->method = r->method;
  io->url = r->url;
  io->headers = r->headers ? r->headers : "";
  if (r->body_len) io->body.assign(reinterpret_cast<const char *>(r->body), r->body_len);
  io->timeout_ms = r->timeout_ms;
  io->max_bytes = r->max_bytes;
  auto job = std::make_unique<HttpJob>();
  job->io = io;
  job->done = done;
  job->ctx = ctx;
  HttpId id = g_http.add(std::move(job));
  if (!id.valid()) return 0;  // after shutdown
  if (r->timeout_ms) {
    // The timer carries the handle, not the job: a finished job's handle is stale.
    uint64_t timer = tureen_pal_timer_start(
        r->timeout_ms, [](void *p) { http_stop(HttpId::from_context(p), "timed out"); }, id.to_context());
    g_http.with(id, [timer](HttpJob &j) { j.timer = timer; });
  }
  std::thread worker;
  try {
    worker = std::thread(http_worker, io, session, id.value());
  } catch (...) {
    if (std::unique_ptr<HttpJob> j = g_http.take(id))
      if (j->timer) tureen_pal_timer_cancel(j->timer);
    return 0;
  }
  g_http.attach(id, std::move(worker));
  return id.value();
}

void tureen_pal_http_cancel(uint64_t handle) { http_stop(HttpId::from_value(handle), "cancelled"); }

// ---- single instance: not implemented on Windows yet ----

int tureen_pal_single_instance(const char *, const char *const *, size_t, tureen_open_urls_fn, void *) { return -1; }

}  // extern "C"
