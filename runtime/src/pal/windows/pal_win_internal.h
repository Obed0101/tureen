// Shared between the Windows PAL files (pal_win.cpp, pal_win_modules.cpp).
#pragma once
#include <windows.h>

#include <functional>
#include <map>
#include <set>
#include <string>
#include <vector>

#include "../../safety/handle.h"
#include "WebView2.h"
#include "tureen/pal.h"

// A command of the window menu bar (WM_COMMAND id -> menu item).
struct tureen_win_command {
  std::string id;
  bool check = false;  // check item: toggles when picked
  std::string role;    // a role item; no menu click, runs the role action
};

// A keyboard shortcut of the window menu bar.
struct tureen_win_accel {
  UINT vk = 0;
  bool ctrl = false, shift = false, alt = false, win = false;
  UINT command = 0;
};

struct tureen_window {
  // This window in the window table of pal_win.cpp; GWLP_USERDATA holds its
  // value, never the pointer.
  tureen::safety::Handle<tureen_window> self;
  HWND hwnd = nullptr;
  ICoreWebView2Controller *ctrl = nullptr;
  ICoreWebView2 *wv = nullptr;
  std::string url, init_js;
  bool devtools = false;
  bool closing = false;
  void (*initial_load)(int) = nullptr;  // update trial: first page load result
  // Window chrome and state (P5a).
  int min_w = 0, min_h = 0;  // logical content minimum
  bool prevent_overflow = false;
  bool has_background = false;
  COREWEBVIEW2_COLOR background{};
  bool start_maximized = false;  // maximize when a hidden window is shown
  std::set<tureen_reply *> replies;
  std::set<tureen_scheme_request *> requests;
  // Standard modules (pal_win_modules.cpp).
  HMENU menu = nullptr;  // menu bar; null without one
  std::map<UINT, tureen_win_command> commands;
  std::vector<tureen_win_accel> accels;
  std::wstring mnemonics;  // Alt+letter keys of the menu bar (lower case)
  bool drop_enabled = false;
  // Pending dialogs and popups: each fails its request when the window goes.
  std::set<std::function<void()> *> pending;
};

std::wstring tureen_win_widen(const char *s, size_t n);
std::wstring tureen_win_widen(const std::string &s);
std::string tureen_win_narrow(const wchar_t *w);
bool tureen_win_known(tureen_window *w);
// Runs `fn` on the main thread from the message loop; false if the loop is gone.
bool tureen_win_post(std::function<void()> fn);

// Hooks into pal_win_modules.cpp.
void tureen_win_modules_init(HINSTANCE inst);
// After the message loop ended: stops and joins the HTTP workers.
void tureen_win_modules_shutdown();
void tureen_win_window_closing(tureen_window *w);  // fails pending dialogs and menus
void tureen_win_window_destroyed(tureen_window *w);
bool tureen_win_menu_command(tureen_window *w, UINT id);
/* Asks the core for permission to quit (the P4b gate); the core quits when
   it allows. Returns the callback result, 1 when there is no callback. */
int tureen_win_request_quit(void);
// A key press in the WebView (AcceleratorKeyPressed) or the host window.
bool tureen_win_key(tureen_window *w, UINT vk, bool system_key, bool from_webview);
// Files dropped on the page arrive as a web message with File objects.
// Drag phases arrive as "tureen-drag:<phase>:<x>:<y>" strings.
extern const wchar_t kTureenDropScript[];
extern const wchar_t kTureenDropMessage[];
void tureen_win_drop(tureen_window *w, ICoreWebView2WebMessageReceivedEventArgs *args);
void tureen_win_drag(tureen_window *w, const std::string &message);
