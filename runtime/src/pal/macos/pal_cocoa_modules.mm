// macOS PAL for the standard modules (include/tureen/pal_modules.h):
//  - dialogs:       NSOpenPanel, NSSavePanel and NSAlert as window sheets
//  - clipboard:     NSPasteboard (text, HTML, PNG; TIFF images are converted to PNG)
//  - shell:         NSWorkspace openURL; file URLs never start programs
//  - notifications: UNUserNotificationCenter, only in a bundled .app; unavailable otherwise
//  - menus:         one NSMenu per window, installed as the main menu while the window is key
//  - drops:         dragging overrides on the WebView (file URLs)
//  - tray:          NSStatusItem
//  - http:          NSURLSession (ephemeral: no cookies, cache or stored credentials), no automatic redirects
#import <UniformTypeIdentifiers/UniformTypeIdentifiers.h>
#import <UserNotifications/UserNotifications.h>

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "pal_cocoa_internal.h"
#include "tureen/pal_modules.h"

namespace {

tureen_pal_module_callbacks g_mcb{};

NSString *ns(const char *s) { return s ? ([NSString stringWithUTF8String:s] ?: @"") : @""; }

// ---- pending operations that must finish when their window closes ----

struct Pending {
  tureen_window *w = nullptr;
  std::function<void()> *entry = nullptr;
  void attach(tureen_window *win, std::function<void()> f) {
    w = win;
    entry = new std::function<void()>(std::move(f));
    w->pending.insert(entry);
  }
  void detach() {
    if (w && entry) {
      w->pending.erase(entry);
      delete entry;
    }
    entry = nullptr;
    w = nullptr;
  }
};

// ---- dialogs ----

struct FileDialog {
  tureen_file_dialog_done done;
  void *ctx;
  Pending pending;
  bool finished = false;
  void finish(tureen_status st, const std::vector<std::string> &paths) {
    if (finished) return;
    finished = true;
    pending.detach();
    std::vector<const char *> p;
    for (const auto &s : paths) p.push_back(s.c_str());
    done(ctx, st, p.data(), p.size());
  }
};

struct MessageDialog {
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

std::string file_path(NSURL *url) {
  NSURL *u = url.filePathURL;  // file reference URLs (file:///.file/id=...)
  const char *p = u.path.fileSystemRepresentation;
  return p ? std::string(p) : std::string();
}

}  // namespace

// ---- menus ----

struct TureenPopup {
  NSMenu *menu = nil;
  tureen_popup_done done;
  void *ctx;
  std::string choice;
  Pending pending;
  bool finished = false;
  void finish(tureen_status st) {
    if (finished) return;
    finished = true;
    pending.detach();
    done(ctx, st, choice.c_str());
  }
};

// Target of a menu item with an id: a window menu, a popup or the tray.
@interface TureenMenuItem : NSObject
@property(nonatomic, assign) tureen_window *w;  // window menus
@property(nonatomic, assign) BOOL tray;
@property(nonatomic, assign) TureenPopup *popup;
@property(nonatomic, copy) NSString *ident;
- (void)pick:(id)sender;
@end

namespace {

bool g_menus_used = false;  // the main menu is left alone until a window sets a menu

// "Ctrl+Shift+S" -> "s" with Command and Shift. Ctrl, Cmd and CmdOrCtrl all
// map to Command, the macOS convention for application shortcuts.
bool key_equivalent(const char *a, NSString **key, NSEventModifierFlags *mods) {
  std::string in = a ? a : "", k;
  if (in.size() >= 2 && in.compare(in.size() - 2, 2, "++") == 0) {  // "Ctrl++"
    k = "+";
    in.resize(in.size() - 2);
  } else {
    size_t plus = in.rfind('+');
    k = plus == std::string::npos ? in : in.substr(plus + 1);
    in = plus == std::string::npos ? std::string() : in.substr(0, plus);
  }
  if (k.empty()) return false;
  std::vector<std::string> parts;
  std::string part;
  for (char c : in + "+") {
    if (c != '+') {
      part += c;
    } else if (!part.empty()) {
      parts.push_back(part);
      part.clear();
    }
  }
  NSEventModifierFlags m = 0;
  for (const std::string &p : parts) {
    if (p == "Ctrl" || p == "Control" || p == "CmdOrCtrl" || p == "CommandOrControl" || p == "Cmd" ||
        p == "Command" || p == "Super" || p == "Meta")
      m |= NSEventModifierFlagCommand;
    else if (p == "Shift") m |= NSEventModifierFlagShift;
    else if (p == "Alt" || p == "Option") m |= NSEventModifierFlagOption;
    else return false;
  }
  NSString *out = nil;
  auto fn = [](unichar c) { return [NSString stringWithCharacters:&c length:1]; };
  if (k.size() == 1 && static_cast<unsigned char>(k[0]) > 0x20 && static_cast<unsigned char>(k[0]) < 0x7f) {
    // Letters are uppercase with Shift, as AppKit expects, lowercase without.
    char c = k[0];
    bool shift = (m & NSEventModifierFlagShift) != 0;
    if (!shift && c >= 'A' && c <= 'Z') c = static_cast<char>(c + 32);
    if (shift && c >= 'a' && c <= 'z') c = static_cast<char>(c - 32);
    out = [NSString stringWithFormat:@"%c", c];
  } else if (k.size() >= 2 && k.size() <= 3 && k[0] == 'F' && k[1] >= '1' && k[1] <= '9') {
    int n = std::atoi(k.c_str() + 1);
    if (n >= 1 && n <= 24) out = fn(static_cast<unichar>(NSF1FunctionKey + n - 1));
  } else {
    static const std::map<std::string, unichar> kNamed = {
        {"Enter", '\r'},
        {"Return", '\r'},
        {"Escape", 0x1b},
        {"Esc", 0x1b},
        {"Tab", '\t'},
        {"Space", ' '},
        {"Backspace", 0x08},
        {"Delete", NSDeleteFunctionKey},
        {"Up", NSUpArrowFunctionKey},
        {"Down", NSDownArrowFunctionKey},
        {"Left", NSLeftArrowFunctionKey},
        {"Right", NSRightArrowFunctionKey},
        {"Home", NSHomeFunctionKey},
        {"End", NSEndFunctionKey},
        {"PageUp", NSPageUpFunctionKey},
        {"PageDown", NSPageDownFunctionKey},
        {"Plus", '+'},
        {"Minus", '-'},
    };
    auto it = kNamed.find(k);
    if (it != kNamed.end()) out = fn(it->second);
  }
  if (!out) return false;
  *key = out;
  *mods = m;
  return true;
}

// GTK-style mnemonics ("_File") have no macOS equivalent: drop the marker.
NSString *menu_title(const char *label) {
  std::string in = label ? label : "", out;
  for (size_t i = 0; i < in.size(); i++) {
    if (in[i] == '_') {
      if (i + 1 < in.size() && in[i + 1] == '_') out += '_', i++;
      continue;
    }
    out += in[i];
  }
  return ns(out.c_str());
}

void fill_menu(NSMenu *menu, const tureen_menu_item *items, size_t count, tureen_window *w, bool tray,
               TureenPopup *popup) {
  menu.autoenablesItems = NO;
  for (size_t i = 0; i < count; i++) {
    const tureen_menu_item &m = items[i];
    if (m.label && std::strcmp(m.label, "-") == 0) {
      [menu addItem:[NSMenuItem separatorItem]];
      continue;
    }
    NSString *title = menu_title(m.label);
    NSMenuItem *item = [[NSMenuItem alloc] initWithTitle:title action:nil keyEquivalent:@""];
    item.enabled = m.enabled ? YES : NO;
    if (m.checked >= 0) item.state = m.checked ? NSControlStateValueOn : NSControlStateValueOff;
    if (m.count) {
      NSMenu *sub = [[NSMenu alloc] initWithTitle:title];
      fill_menu(sub, m.items, m.count, w, tray, popup);
      item.submenu = sub;
    } else if (m.id && *m.id) {
      TureenMenuItem *t = [TureenMenuItem new];
      t.w = w;
      t.tray = tray ? YES : NO;
      t.popup = popup;
      t.ident = ns(m.id);
      item.target = t;
      item.action = @selector(pick:);
      item.representedObject = t;  // the target is weak
    }
    NSString *key = nil;
    NSEventModifierFlags mods = 0;
    if (!tray && !popup && m.accelerator && key_equivalent(m.accelerator, &key, &mods)) {
      item.keyEquivalent = key;
      item.keyEquivalentModifierMask = mods;
    }
    [menu addItem:item];
  }
}

// The application menu: the first item of every main menu (macOS shows it
// under the application name).
NSMenuItem *app_menu_item() {
  NSString *name = NSProcessInfo.processInfo.processName;
  NSMenu *app = [[NSMenu alloc] initWithTitle:name];
  [app addItemWithTitle:[@"Hide " stringByAppendingString:name] action:@selector(hide:) keyEquivalent:@"h"];
  NSMenuItem *others = [app addItemWithTitle:@"Hide Others" action:@selector(hideOtherApplications:)
                               keyEquivalent:@"h"];
  others.keyEquivalentModifierMask = NSEventModifierFlagCommand | NSEventModifierFlagOption;
  [app addItemWithTitle:@"Show All" action:@selector(unhideAllApplications:) keyEquivalent:@""];
  [app addItem:[NSMenuItem separatorItem]];
  // Closing every window ends the app the same way the close buttons do.
  NSMenuItem *quit = [app addItemWithTitle:[@"Quit " stringByAppendingString:name]
                                    action:@selector(tureenCloseAll:)
                             keyEquivalent:@"q"];
  quit.target = NSApp;
  NSMenuItem *item = [[NSMenuItem alloc] initWithTitle:name action:nil keyEquivalent:@""];
  item.submenu = app;
  return item;
}

NSMenu *g_base_menu = nil;

void install_menu(tureen_window *w) {
  if (!g_menus_used) return;
  if (!g_base_menu) {
    g_base_menu = [NSMenu new];
    [g_base_menu addItem:app_menu_item()];
  }
  NSApp.mainMenu = (w && w->menu) ? w->menu : g_base_menu;
}

// ---- notifications ----

uint64_t g_next_note = 1;

bool bundled_app() {
  NSBundle *b = NSBundle.mainBundle;
  return b.bundleIdentifier.length > 0 && [b.bundlePath.pathExtension isEqualToString:@"app"];
}

// ---- tray ----

NSStatusItem *g_status = nil;
NSMenu *g_tray_menu = nil;

// ---- http ----

struct Http {
  uint64_t handle;
  NSURLSessionDataTask *task = nil;
  NSTimer *timer = nil;
  bool timed_out = false, too_big = false;
  size_t max_bytes;
  std::string body;
  NSHTTPURLResponse *response = nil;
  tureen_http_done done;
  void *ctx;
};
std::map<uint64_t, Http *> g_http;
uint64_t g_next_http = 1;

void http_finish(Http *h, tureen_status st, const char *error) {
  [h->timer invalidate];
  h->timer = nil;
  int status = 0;
  __block std::string headers;
  if (st == TUREEN_OK) {
    status = static_cast<int>(h->response.statusCode);
    [h->response.allHeaderFields enumerateKeysAndObjectsUsingBlock:^(id k, id v, BOOL *) {
      if (![k isKindOfClass:NSString.class] || ![v isKindOfClass:NSString.class]) return;
      std::string line = std::string([k UTF8String] ?: "") + ": " + ([v UTF8String] ?: "");
      if (line.find('\n') == std::string::npos && line.find('\r') == std::string::npos) headers += line + "\n";
    }];
  }
  g_http.erase(h->handle);
  h->done(h->ctx, st, status, headers.c_str(), reinterpret_cast<const uint8_t *>(h->body.data()), h->body.size(),
          error);
  delete h;
}

Http *http_for(NSURLSessionTask *task) {
  auto it = g_http.find(static_cast<uint64_t>(task.taskDescription.longLongValue));
  return it != g_http.end() && it->second->task == task ? it->second : nullptr;
}

}  // namespace

@implementation TureenMenuItem
- (void)pick:(id)sender {
  if (self.popup) {
    self.popup->choice = self.ident.UTF8String ?: "";
    return;
  }
  if (!g_mcb.on_menu) return;
  if (self.tray) g_mcb.on_menu(g_mcb.ctx, nullptr, self.ident.UTF8String ?: "");
  else if (tureen_cocoa_known(self.w)) g_mcb.on_menu(g_mcb.ctx, self.w, self.ident.UTF8String ?: "");
}
@end

@interface NSApplication (Tureen)
- (void)tureenCloseAll:(id)sender;
@end

@implementation NSApplication (Tureen)
- (void)tureenCloseAll:(id)sender {
  for (NSWindow *win in [self.windows copy])
    if ([win.delegate conformsToProtocol:@protocol(WKNavigationDelegate)]) [win performClose:sender];
}
@end

@interface TureenNotes : NSObject <UNUserNotificationCenterDelegate>
@end

@implementation TureenNotes
- (void)userNotificationCenter:(UNUserNotificationCenter *)center
       willPresentNotification:(UNNotification *)notification
         withCompletionHandler:(void (^)(UNNotificationPresentationOptions))completionHandler {
  // Show the banner also while the app is in front, as on Linux.
  completionHandler(UNNotificationPresentationOptionBanner | UNNotificationPresentationOptionList);
}
- (void)userNotificationCenter:(UNUserNotificationCenter *)center
    didReceiveNotificationResponse:(UNNotificationResponse *)response
             withCompletionHandler:(void (^)(void))completionHandler {
  NSString *ident = response.notification.request.identifier;
  if ([response.actionIdentifier isEqualToString:UNNotificationDefaultActionIdentifier] &&
      [ident hasPrefix:@"tureen."]) {
    uint64_t id = strtoull([ident substringFromIndex:7].UTF8String, nullptr, 10);
    dispatch_async(dispatch_get_main_queue(), ^{
      if (id && g_mcb.on_notification_click) g_mcb.on_notification_click(g_mcb.ctx, id);
    });
  }
  completionHandler();
}
@end

namespace {
UNUserNotificationCenter *note_center() {
  static TureenNotes *delegate = nil;
  if (!bundled_app()) return nil;  // UNUserNotificationCenter needs a bundle
  UNUserNotificationCenter *c = [UNUserNotificationCenter currentNotificationCenter];
  if (!delegate) {
    delegate = [TureenNotes new];
    c.delegate = delegate;
  }
  return c;
}
}  // namespace

@interface TureenTrayTarget : NSObject
- (void)click:(id)sender;
@end

@implementation TureenTrayTarget
- (void)click:(id)sender {
  if (g_mcb.on_tray_click) g_mcb.on_tray_click(g_mcb.ctx);
  // Any click also opens the menu, as status items do on macOS.
  if (g_tray_menu && g_status) {
    NSStatusBarButton *b = g_status.button;
    [g_tray_menu popUpMenuPositioningItem:nil atLocation:NSMakePoint(0, NSHeight(b.bounds) + 4) inView:b];
  }
}
@end

@interface TureenHttpDelegate : NSObject <NSURLSessionDataDelegate>
@end

@implementation TureenHttpDelegate
- (void)URLSession:(NSURLSession *)session
                          task:(NSURLSessionTask *)task
    willPerformHTTPRedirection:(NSHTTPURLResponse *)response
                    newRequest:(NSURLRequest *)request
             completionHandler:(void (^)(NSURLRequest *))completionHandler {
  completionHandler(nil);  // the 3xx arrives as is; the core checks the scope
}
- (void)URLSession:(NSURLSession *)session
              dataTask:(NSURLSessionDataTask *)task
    didReceiveResponse:(NSURLResponse *)response
     completionHandler:(void (^)(NSURLSessionResponseDisposition))completionHandler {
  Http *h = http_for(task);
  if (!h || ![response isKindOfClass:NSHTTPURLResponse.class]) return completionHandler(NSURLSessionResponseCancel);
  h->response = static_cast<NSHTTPURLResponse *>(response);
  if (response.expectedContentLength > 0 && static_cast<uint64_t>(response.expectedContentLength) > h->max_bytes) {
    h->too_big = true;
    return completionHandler(NSURLSessionResponseCancel);
  }
  completionHandler(NSURLSessionResponseAllow);
}
- (void)URLSession:(NSURLSession *)session dataTask:(NSURLSessionDataTask *)task didReceiveData:(NSData *)data {
  Http *h = http_for(task);
  if (!h || h->too_big) return;
  if (h->body.size() + data.length > h->max_bytes) {
    h->too_big = true;
    [task cancel];
    return;
  }
  [data enumerateByteRangesUsingBlock:^(const void *bytes, NSRange range, BOOL *) {
    h->body.append(static_cast<const char *>(bytes), range.length);
  }];
}
- (void)URLSession:(NSURLSession *)session task:(NSURLSessionTask *)task didCompleteWithError:(NSError *)error {
  Http *h = http_for(task);
  if (!h) return;
  if (h->too_big) return http_finish(h, TUREEN_ERROR, "the response is larger than maxBytes");
  if (h->timed_out) return http_finish(h, TUREEN_ERROR, "timed out");
  if (error) {
    std::string e = error.code == NSURLErrorCancelled ? "cancelled"
                    : error.code == NSURLErrorTimedOut ? "timed out"
                                                       : (error.localizedDescription.UTF8String ?: "request failed");
    return http_finish(h, TUREEN_ERROR, e.c_str());
  }
  if (!h->response) return http_finish(h, TUREEN_ERROR, "no HTTP response");
  http_finish(h, TUREEN_OK, nullptr);
}
@end

namespace {
NSURLSession *http_session() {
  static NSURLSession *s = nil;
  if (!s) {
    NSURLSessionConfiguration *c = [NSURLSessionConfiguration ephemeralSessionConfiguration];
    c.HTTPCookieStorage = nil;
    c.HTTPShouldSetCookies = NO;
    c.HTTPCookieAcceptPolicy = NSHTTPCookieAcceptPolicyNever;
    c.URLCache = nil;
    c.URLCredentialStorage = nil;
    c.requestCachePolicy = NSURLRequestReloadIgnoringLocalCacheData;
    c.timeoutIntervalForRequest = 610;  // the core sets the real deadline
    c.timeoutIntervalForResource = 610;
    c.TLSMinimumSupportedProtocolVersion = tls_protocol_version_TLSv12;
    c.HTTPAdditionalHeaders = @{@"User-Agent" : @"Tureen/0.6"};
    s = [NSURLSession sessionWithConfiguration:c
                                      delegate:[TureenHttpDelegate new]
                                 delegateQueue:NSOperationQueue.mainQueue];
  }
  return s;
}

// shell.open with a file URL opens documents and folders, never programs:
// applications and other packages, files with an execute bit, and document
// types that macOS runs or that point at other files are refused.
bool launches_code(NSString *path) {
  NSFileManager *fm = NSFileManager.defaultManager;
  BOOL dir = NO;
  if (![fm fileExistsAtPath:path isDirectory:&dir]) return true;
  if (dir) return [NSWorkspace.sharedWorkspace isFilePackageAtPath:path];
  if ([fm isExecutableFileAtPath:path]) return true;
  static NSSet *kExtensions = [NSSet setWithArray:@[
    @"app", @"command", @"tool", @"terminal", @"fileloc", @"inetloc", @"webloc", @"jar", @"workflow", @"action",
    @"scpt", @"scptd", @"applescript", @"pkg", @"mpkg", @"prefpane", @"dylib", @"so", @"kext", @"bundle", @"plugin",
    @"saver", @"dmg", @"shortcut", @"url", @"desktop", @"sh", @"zsh", @"bash", @"csh", @"py", @"pl", @"rb", @"js",
    @"jxa", @"osax", @"mobileconfig", @"service", @"appex", @"xpc", @"systemextension", @"configprofile", @"definition"
  ]];
  if ([kExtensions containsObject:path.pathExtension.lowercaseString]) return true;
  UTType *type = nil;
  [[NSURL fileURLWithPath:path] getResourceValue:&type forKey:NSURLContentTypeKey error:nil];
  if (!type) return true;
  for (UTType *t in @[ UTTypeApplication, UTTypeExecutable, UTTypeScript, UTTypePackage, UTTypeBundle,
                       UTTypeInternetLocation, UTTypeSymbolicLink, UTTypeAliasFile ])
    if ([type conformsToType:t]) return true;
  return false;
}

}  // namespace

// ---- window hooks (pal_cocoa_internal.h) ----

void tureen_cocoa_window_closing(tureen_window *w) {
  while (!w->pending.empty()) {
    auto close = **w->pending.begin();  // the callback detaches and destroys the registered copy
    close();
  }
  if (w->menu && NSApp.mainMenu == w->menu) install_menu(nullptr);
  w->menu = nil;
}

void tureen_cocoa_window_key(tureen_window *w) { install_menu(w); }

@implementation TureenWebView
- (NSArray<NSURL *> *)tureenDroppedFiles:(id<NSDraggingInfo>)info {
  tureen_window *w = self.tureenWindow;
  if (!tureen_cocoa_known(w) || !w->drop_enabled || !g_mcb.on_drop) return nil;
  NSArray<NSURL *> *urls = [info.draggingPasteboard readObjectsForClasses:@[ NSURL.class ]
                                                                  options:@{NSPasteboardURLReadingFileURLsOnlyKey : @YES}];
  return urls.count ? urls : nil;
}
// While drops are enabled, file drags go to the runtime, not to the page.
- (NSDragOperation)draggingEntered:(id<NSDraggingInfo>)info {
  if ([self tureenDroppedFiles:info]) return NSDragOperationCopy;
  return [super draggingEntered:info];
}
- (NSDragOperation)draggingUpdated:(id<NSDraggingInfo>)info {
  if ([self tureenDroppedFiles:info]) return NSDragOperationCopy;
  return [super draggingUpdated:info];
}
- (void)draggingExited:(id<NSDraggingInfo>)info {
  if (![self tureenDroppedFiles:info]) [super draggingExited:info];
}
- (BOOL)prepareForDragOperation:(id<NSDraggingInfo>)info {
  if ([self tureenDroppedFiles:info]) return YES;
  return [super prepareForDragOperation:info];
}
- (BOOL)performDragOperation:(id<NSDraggingInfo>)info {
  NSArray<NSURL *> *urls = [self tureenDroppedFiles:info];
  if (!urls) return [super performDragOperation:info];
  std::vector<std::string> paths;
  for (NSURL *u in urls) {
    if (paths.size() >= 4096) break;
    std::string p = file_path(u);
    if (!p.empty()) paths.push_back(p);
  }
  std::vector<const char *> ptrs;
  for (const auto &s : paths) ptrs.push_back(s.c_str());
  if (!ptrs.empty()) g_mcb.on_drop(g_mcb.ctx, self.tureenWindow, ptrs.data(), ptrs.size());
  return YES;
}
- (void)concludeDragOperation:(id<NSDraggingInfo>)info {
  if (![self tureenDroppedFiles:info]) [super concludeDragOperation:info];
}
@end

extern "C" {

void tureen_pal_set_module_callbacks(const tureen_pal_module_callbacks *cb) {
  g_mcb = cb ? *cb : tureen_pal_module_callbacks{};
}

tureen_status tureen_pal_dialog_file(tureen_window *w, const tureen_file_dialog *d, tureen_file_dialog_done done,
                                     void *ctx) {
  if (!tureen_cocoa_known(w) || !d || !done) return TUREEN_INVALID_ARGUMENT;
  NSSavePanel *panel;
  if (d->mode == TUREEN_DIALOG_SAVE) {
    panel = [NSSavePanel savePanel];
    panel.canCreateDirectories = YES;
    if (d->default_name) panel.nameFieldStringValue = ns(d->default_name);
  } else {
    NSOpenPanel *open = [NSOpenPanel openPanel];
    bool folder = d->mode == TUREEN_DIALOG_OPEN_FOLDER;
    open.canChooseFiles = folder ? NO : YES;
    open.canChooseDirectories = folder ? YES : NO;
    open.allowsMultipleSelection = d->multiple && !folder ? YES : NO;
    open.resolvesAliases = YES;
    panel = open;
  }
  if (d->title) {
    panel.title = ns(d->title);
    panel.message = ns(d->title);  // sheets show no title bar
  }
  if (d->default_path) panel.directoryURL = [NSURL fileURLWithPath:ns(d->default_path) isDirectory:YES];
  // Panels have no filter menu: the union of the filters applies.
  NSMutableArray<UTType *> *types = [NSMutableArray array];
  bool any = false;
  for (size_t i = 0; i < d->filter_count; i++)
    for (size_t k = 0; k < d->filters[i].count; k++) {
      const char *e = d->filters[i].extensions[k];
      if (!e || !*e || std::strcmp(e, "*") == 0) {
        any = true;
        continue;
      }
      if (UTType *t = [UTType typeWithFilenameExtension:ns(e)]) [types addObject:t];
    }
  if (!any && types.count && d->mode != TUREEN_DIALOG_OPEN_FOLDER) {
    panel.allowedContentTypes = types;
    if (d->mode == TUREEN_DIALOG_SAVE) panel.allowsOtherFileTypes = YES;
  }
  auto fd = std::make_shared<FileDialog>();
  fd->done = done;
  fd->ctx = ctx;
  NSWindow *win = w->win;
  fd->pending.attach(w, [fd, panel, win] {
    fd->finish(TUREEN_ERROR, {});
    [win endSheet:panel returnCode:NSModalResponseAbort];
  });
  bool save = d->mode == TUREEN_DIALOG_SAVE;
  [panel beginSheetModalForWindow:win
                completionHandler:^(NSModalResponse r) {
                  std::vector<std::string> paths;
                  if (r == NSModalResponseOK) {
                    if (save) {
                      std::string p = file_path(panel.URL);
                      if (!p.empty()) paths.push_back(p);
                    } else {
                      for (NSURL *u in static_cast<NSOpenPanel *>(panel).URLs) {
                        std::string p = file_path(u);
                        if (!p.empty()) paths.push_back(p);
                      }
                    }
                  }
                  fd->finish(TUREEN_OK, paths);
                }];
  return TUREEN_OK;
}

tureen_status tureen_pal_dialog_message(tureen_window *w, const char *title, const char *message,
                                        tureen_message_kind kind, int confirm, tureen_message_done done, void *ctx) {
  if (!tureen_cocoa_known(w) || !message || !done) return TUREEN_INVALID_ARGUMENT;
  NSAlert *alert = [NSAlert new];
  alert.alertStyle = kind == TUREEN_MESSAGE_ERROR     ? NSAlertStyleCritical
                     : kind == TUREEN_MESSAGE_WARNING ? NSAlertStyleWarning
                                                      : NSAlertStyleInformational;
  if (title) {
    alert.messageText = ns(title);
    alert.informativeText = ns(message);
  } else {
    alert.messageText = ns(message);
  }
  if (confirm) {
    [alert addButtonWithTitle:@"Yes"];  // Return
    [alert addButtonWithTitle:@"No"].keyEquivalent = @"\033";  // Escape
  } else {
    [alert addButtonWithTitle:@"OK"];
  }
  auto md = std::make_shared<MessageDialog>();
  md->done = done;
  md->ctx = ctx;
  NSWindow *win = w->win;
  md->pending.attach(w, [md, alert, win] {
    md->finish(TUREEN_ERROR, 0);
    [win endSheet:alert.window returnCode:NSModalResponseAbort];
  });
  [alert beginSheetModalForWindow:win
                completionHandler:^(NSModalResponse r) {
                  md->finish(TUREEN_OK, r == NSAlertFirstButtonReturn ? 1 : 0);
                }];
  return TUREEN_OK;
}

tureen_status tureen_pal_clipboard_read(tureen_clip_kind kind, tureen_clip_done done, void *ctx) {
  if (!done) return TUREEN_INVALID_ARGUMENT;
  NSPasteboard *pb = NSPasteboard.generalPasteboard;
  if (kind == TUREEN_CLIP_PNG) {
    NSData *d = [pb dataForType:NSPasteboardTypePNG];
    if (!d) {
      // Screenshots and many apps put TIFF only.
      NSData *tiff = [pb dataForType:NSPasteboardTypeTIFF];
      NSBitmapImageRep *rep = tiff ? [NSBitmapImageRep imageRepWithData:tiff] : nil;
      d = rep ? [rep representationUsingType:NSBitmapImageFileTypePNG properties:@{}] : nil;
    }
    done(ctx, TUREEN_OK, static_cast<const uint8_t *>(d.bytes), d.length);
    return TUREEN_OK;
  }
  NSString *s = [pb stringForType:kind == TUREEN_CLIP_HTML ? NSPasteboardTypeHTML : NSPasteboardTypeString];
  const char *u = s.UTF8String;
  done(ctx, TUREEN_OK, reinterpret_cast<const uint8_t *>(u ? u : ""), u ? std::strlen(u) : 0);
  return TUREEN_OK;
}

tureen_status tureen_pal_clipboard_write(tureen_clip_kind kind, const uint8_t *data, size_t len, const char *alt) {
  if (!data && len) return TUREEN_INVALID_ARGUMENT;
  if (len > (64u << 20)) return TUREEN_INVALID_ARGUMENT;
  NSPasteboard *pb = NSPasteboard.generalPasteboard;
  if (kind == TUREEN_CLIP_PNG) {
    [pb clearContents];
    return [pb setData:[NSData dataWithBytes:data length:len] forType:NSPasteboardTypePNG] ? TUREEN_OK : TUREEN_ERROR;
  }
  NSString *s = len ? [[NSString alloc] initWithBytes:data length:len encoding:NSUTF8StringEncoding] : @"";
  if (!s) return TUREEN_INVALID_ARGUMENT;
  if (kind == TUREEN_CLIP_TEXT) {
    [pb clearContents];
    return [pb setString:s forType:NSPasteboardTypeString] ? TUREEN_OK : TUREEN_ERROR;
  }
  [pb declareTypes:alt ? @[ NSPasteboardTypeHTML, NSPasteboardTypeString ] : @[ NSPasteboardTypeHTML ] owner:nil];
  BOOL ok = [pb setString:s forType:NSPasteboardTypeHTML];
  if (ok && alt) ok = [pb setString:ns(alt) forType:NSPasteboardTypeString];
  return ok ? TUREEN_OK : TUREEN_ERROR;
}

tureen_status tureen_pal_open_uri(const char *uri) {
  if (!uri || !*uri) return TUREEN_INVALID_ARGUMENT;
  NSURL *url = [NSURL URLWithString:ns(uri)];
  NSString *scheme = url.scheme.lowercaseString;
  if (!url || !scheme) return TUREEN_INVALID_ARGUMENT;
  if ([scheme isEqualToString:@"file"]) {
    NSString *path = url.path.stringByResolvingSymlinksInPath;
    if (!path.length || !path.isAbsolutePath) return TUREEN_INVALID_ARGUMENT;
    if (launches_code(path)) return TUREEN_INVALID_ARGUMENT;
    url = [NSURL fileURLWithPath:path];
  } else if (![scheme isEqualToString:@"http"] && ![scheme isEqualToString:@"https"] &&
             ![scheme isEqualToString:@"mailto"]) {
    return TUREEN_INVALID_ARGUMENT;
  }
  return [NSWorkspace.sharedWorkspace openURL:url] ? TUREEN_OK : TUREEN_ERROR;
}

int tureen_pal_notification_state(void) {
  UNUserNotificationCenter *c = note_center();
  if (!c) return -1;
  __block UNAuthorizationStatus status = UNAuthorizationStatusNotDetermined;
  dispatch_semaphore_t sem = dispatch_semaphore_create(0);
  [c getNotificationSettingsWithCompletionHandler:^(UNNotificationSettings *s) {
    status = s.authorizationStatus;
    dispatch_semaphore_signal(sem);
  }];
  if (dispatch_semaphore_wait(sem, dispatch_time(DISPATCH_TIME_NOW, 2 * NSEC_PER_SEC)) != 0) return -1;
  // Not asked yet: the first notification.show asks the user.
  return status == UNAuthorizationStatusDenied ? 0 : 1;
}

tureen_status tureen_pal_notification_show(const char *title, const char *body, uint64_t *id) {
  if (!title || !id) return TUREEN_INVALID_ARGUMENT;
  UNUserNotificationCenter *c = note_center();
  if (!c) return TUREEN_UNSUPPORTED;
  uint64_t ours = g_next_note++;
  *id = ours;
  UNMutableNotificationContent *content = [UNMutableNotificationContent new];
  content.title = ns(title);
  content.body = ns(body);
  NSString *ident = [NSString stringWithFormat:@"tureen.%llu", static_cast<unsigned long long>(ours)];
  UNNotificationRequest *req = [UNNotificationRequest requestWithIdentifier:ident content:content trigger:nil];
  [c requestAuthorizationWithOptions:UNAuthorizationOptionAlert | UNAuthorizationOptionSound
                   completionHandler:^(BOOL granted, NSError *) {
                     if (granted) [c addNotificationRequest:req withCompletionHandler:nil];
                   }];
  return TUREEN_OK;
}

tureen_status tureen_pal_window_set_menu(tureen_window *w, const tureen_menu_item *items, size_t count) {
  if (!tureen_cocoa_known(w) || (!items && count)) return TUREEN_INVALID_ARGUMENT;
  g_menus_used = true;
  if (count == 0) {
    w->menu = nil;
  } else {
    NSMenu *bar = [NSMenu new];
    bar.autoenablesItems = NO;
    [bar addItem:app_menu_item()];
    fill_menu(bar, items, count, w, false, nullptr);
    w->menu = bar;
  }
  // The menu bar belongs to the key window; without one, to the last window
  // that set a menu.
  if (NSApp.keyWindow == w->win || NSApp.keyWindow == nil) install_menu(w);
  return TUREEN_OK;
}

tureen_status tureen_pal_window_popup_menu(tureen_window *w, const tureen_menu_item *items, size_t count,
                                           tureen_popup_done done, void *ctx) {
  if (!tureen_cocoa_known(w) || !items || !count || !done) return TUREEN_INVALID_ARGUMENT;
  auto p = std::make_shared<TureenPopup>();
  p->menu = [NSMenu new];
  p->done = done;
  p->ctx = ctx;
  fill_menu(p->menu, items, count, w, false, p.get());
  p->pending.attach(w, [p] {
    p->finish(TUREEN_ERROR);
    [p->menu cancelTrackingWithoutAnimation];
  });
  // Menu tracking runs a nested loop: start it from the main queue, not
  // from inside the call.
  dispatch_async(dispatch_get_main_queue(), ^{
    if (p->finished) return;
    if (!tureen_cocoa_known(w)) return p->finish(TUREEN_ERROR);
    NSPoint at = [w->view convertPoint:w->win.mouseLocationOutsideOfEventStream fromView:nil];
    NSRect b = w->view.bounds;
    at.x = std::min(std::max(at.x, NSMinX(b)), NSMaxX(b));
    at.y = std::min(std::max(at.y, NSMinY(b)), NSMaxY(b));
    [p->menu popUpMenuPositioningItem:nil atLocation:at inView:w->view];
    // The picked item's action has run; finish after anything it queued.
    dispatch_async(dispatch_get_main_queue(), ^{
      p->finish(TUREEN_OK);
    });
  });
  return TUREEN_OK;
}

tureen_status tureen_pal_window_set_drop(tureen_window *w, int enabled) {
  if (!tureen_cocoa_known(w)) return TUREEN_INVALID_ARGUMENT;
  w->drop_enabled = enabled != 0;
  return TUREEN_OK;
}

tureen_status tureen_pal_tray_set(const char *tooltip, const uint8_t *png, size_t png_len,
                                  const tureen_menu_item *items, size_t count) {
  if ((!items && count) || (!png && png_len)) return TUREEN_INVALID_ARGUMENT;
  NSImage *image = nil;
  if (png && png_len) {
    image = [[NSImage alloc] initWithData:[NSData dataWithBytes:png length:png_len]];
    if (!image || !image.isValid || image.size.width <= 0 || image.size.height <= 0) return TUREEN_INVALID_ARGUMENT;
    // Fit the menu bar (18 points high), keeping the aspect ratio.
    CGFloat scale = 18.0 / std::max(image.size.width, image.size.height);
    image.size = NSMakeSize(image.size.width * scale, image.size.height * scale);
  }
  static TureenTrayTarget *target = [TureenTrayTarget new];
  if (!g_status) {
    g_status = [NSStatusBar.systemStatusBar statusItemWithLength:NSVariableStatusItemLength];
    g_status.button.target = target;
    g_status.button.action = @selector(click:);
    [g_status.button sendActionOn:NSEventMaskLeftMouseUp | NSEventMaskRightMouseUp];
  }
  NSStatusBarButton *button = g_status.button;
  if (image) {
    button.image = image;
    button.title = @"";
  } else if (!button.image) {
    // No icon yet: show the tooltip (or the app name) as text.
    button.title = tooltip && *tooltip ? ns(tooltip) : NSProcessInfo.processInfo.processName;
  }
  button.toolTip = tooltip && *tooltip ? ns(tooltip) : nil;
  if (count) {
    NSMenu *menu = [NSMenu new];
    fill_menu(menu, items, count, nullptr, true, nullptr);
    g_tray_menu = menu;
  } else {
    g_tray_menu = nil;
  }
  return TUREEN_OK;
}

tureen_status tureen_pal_tray_remove(void) {
  if (g_tray_menu) [g_tray_menu cancelTrackingWithoutAnimation];
  g_tray_menu = nil;
  if (g_status) [NSStatusBar.systemStatusBar removeStatusItem:g_status];
  g_status = nil;
  return TUREEN_OK;
}

uint64_t tureen_pal_http_request(const tureen_http_request *r, tureen_http_done done, void *ctx) {
  if (!r || !r->url || !r->method || !done) return 0;
  NSURL *url = [NSURL URLWithString:ns(r->url)];
  if (!url || !url.host) return 0;
  NSMutableURLRequest *req = [NSMutableURLRequest requestWithURL:url];
  req.HTTPMethod = ns(r->method);
  req.HTTPShouldHandleCookies = NO;
  std::string all = r->headers ? r->headers : "";
  for (size_t pos = 0; pos < all.size();) {
    size_t end = all.find('\n', pos);
    if (end == std::string::npos) end = all.size();
    std::string line = all.substr(pos, end - pos);
    pos = end + 1;
    size_t c = line.find(": ");
    if (c != std::string::npos)
      [req addValue:ns(line.substr(c + 2).c_str()) forHTTPHeaderField:ns(line.substr(0, c).c_str())];
  }
  if (r->body_len) {
    req.HTTPBody = [NSData dataWithBytes:r->body length:r->body_len];
    if (![req valueForHTTPHeaderField:@"Content-Type"])
      [req setValue:@"text/plain;charset=utf-8" forHTTPHeaderField:@"Content-Type"];
  }
  auto *h = new Http{};
  h->handle = g_next_http++;
  h->max_bytes = r->max_bytes;
  h->done = done;
  h->ctx = ctx;
  h->task = [http_session() dataTaskWithRequest:req];
  h->task.taskDescription = [NSString stringWithFormat:@"%llu", static_cast<unsigned long long>(h->handle)];
  g_http[h->handle] = h;
  if (r->timeout_ms) {
    uint64_t handle = h->handle;
    h->timer = [NSTimer timerWithTimeInterval:r->timeout_ms / 1000.0
                                      repeats:NO
                                        block:^(NSTimer *) {
                                          auto it = g_http.find(handle);
                                          if (it == g_http.end()) return;
                                          it->second->timer = nil;
                                          it->second->timed_out = true;
                                          [it->second->task cancel];
                                        }];
    [NSRunLoop.mainRunLoop addTimer:h->timer forMode:NSRunLoopCommonModes];
  }
  [h->task resume];
  return h->handle;
}

void tureen_pal_http_cancel(uint64_t handle) {
  auto it = g_http.find(handle);
  if (it != g_http.end()) [it->second->task cancel];
}

// Single instance is not implemented on macOS yet: every launch runs on its own.
int tureen_pal_single_instance(const char *, const char *const *, size_t, tureen_open_urls_fn, void *) { return -1; }

}  // extern "C"
