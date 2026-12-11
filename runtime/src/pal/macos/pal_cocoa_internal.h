// Shared between the Cocoa PAL files (pal_cocoa.mm, pal_cocoa_modules.mm).
#pragma once
#import <Cocoa/Cocoa.h>
#import <WebKit/WebKit.h>

#include <functional>
#include <set>

#include "tureen/pal.h"

@class TureenDelegate;

// The WebView of every window: file drops reach the runtime through it
// when the dragdrop module enabled them (pal_cocoa_modules.mm).
@interface TureenWebView : WKWebView
@property(nonatomic, assign) tureen_window *tureenWindow;
@end

struct tureen_window {
  NSWindow *win = nil;
  TureenWebView *view = nil;
  TureenDelegate *delegate = nil;
  bool closing = false;
  void (*initial_load)(int) = nullptr;  // update trial: first page load result
  int main_status = 0;                  // HTTP status of the last main-frame response
  std::set<tureen_reply *> replies;
  std::set<tureen_scheme_request *> requests;
  // Pending dialogs and popups: called when the window goes, they finish
  // with an error and remove themselves.
  std::set<std::function<void()> *> pending;
  NSMenu *menu = nil;  // menu module: the menu bar while this window is key
  bool drop_enabled = false;
};

bool tureen_cocoa_known(tureen_window *w);
// The window is closing: fails its pending dialogs and menus.
void tureen_cocoa_window_closing(tureen_window *w);
// The window became key: its menu bar becomes the application's main menu.
void tureen_cocoa_window_key(tureen_window *w);
