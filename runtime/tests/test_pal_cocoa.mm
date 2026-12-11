// The macOS PAL services of the standard modules against AppKit, without the
// core: clipboard, file and message dialogs, menus and key equivalents, the
// tray, file drops, shell.open refusals, notifications in an unbundled
// process and HTTP against a loopback server. Needs a logged-in GUI session
// (the hosted macOS runners have one).
#import <Cocoa/Cocoa.h>
#import <UniformTypeIdentifiers/UniformTypeIdentifiers.h>
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include <atomic>
#include <csignal>
#include <chrono>
#include <filesystem>
#include <functional>
#include <string>
#include <thread>
#include <vector>

#include "check.h"
#include "pal_cocoa_internal.h"
#include "tureen/pal_modules.h"

// Test access to the drop filter of the WebView (pal_cocoa_modules.mm).
@interface TureenWebView (Test)
- (NSArray<NSURL *> *)tureenDroppedFiles:(id<NSDraggingInfo>)info;
@end

// Just enough of NSDraggingInfo for the WebView's drop overrides.
@interface FakeDrag : NSObject
@property(nonatomic, strong) NSPasteboard *draggingPasteboard;
@end
@implementation FakeDrag
- (NSPoint)draggingLocation {
  return NSMakePoint(10, 10);
}
- (NSDragOperation)draggingSourceOperationMask {
  return NSDragOperationCopy;
}
@end

namespace {

tureen_window *g_w = nullptr;
std::vector<std::pair<tureen_window *, std::string>> g_menu;
std::vector<std::vector<std::string>> g_drops;
int g_tray_clicks = 0;
int g_pick = -2;  // menu item the next tracked menu activates; -1 dismisses, -2 leaves it alone
std::string g_tmp;

bool spin(const std::function<bool()> &done, double seconds) {
  NSDate *end = [NSDate dateWithTimeIntervalSinceNow:seconds];
  while (!done()) {
    if ([end timeIntervalSinceNow] <= 0) return false;
    @autoreleasepool {
      NSEvent *e = [NSApp nextEventMatchingMask:NSEventMaskAny
                                      untilDate:[NSDate dateWithTimeIntervalSinceNow:0.02]
                                         inMode:NSDefaultRunLoopMode
                                        dequeue:YES];
      if (e) [NSApp sendEvent:e];
    }
  }
  return true;
}

void settle(double seconds) {
  spin([] { return false; }, seconds);
}

// ---- PAL callbacks ----

void on_message(void *, tureen_window *, const char *, const uint8_t *, size_t, tureen_reply *r) {
  tureen_pal_reply(r, reinterpret_cast<const uint8_t *>("null"), 4);
}
void on_scheme(void *, tureen_window *, tureen_scheme_request *r) {
  static const char kPage[] = "<!doctype html><title>pal test</title><p>pal test</p>";
  tureen_pal_scheme_finish(r, 200, "text/html", nullptr, reinterpret_cast<const uint8_t *>(kPage), sizeof kPage - 1);
}
int on_navigate(void *, tureen_window *, const char *) { return 1; }
void on_close(void *, tureen_window *) {}
void on_document(void *, tureen_window *) {}

tureen_window *open_window(const char *title) {
  tureen_window_desc d{};
  d.title = title;
  d.width = 640;
  d.height = 480;
  d.url = "tureen://app/index.html";
  tureen_window *w = nullptr;
  CHECK(tureen_pal_window_create(&d, &w) == TUREEN_OK);
  settle(0.5);
  return w;
}

// ---- views ----

NSView *find_view(NSView *v, const std::function<bool(NSView *)> &match) {
  if (!v) return nil;
  if (match(v)) return v;
  for (NSView *s in v.subviews)
    if (NSView *f = find_view(s, match)) return f;
  return nil;
}

NSButton *sheet_button(NSWindow *sheet, NSString *title) {
  return static_cast<NSButton *>(find_view(sheet.contentView, [&](NSView *v) {
    return [v isKindOfClass:NSButton.class] && [static_cast<NSButton *>(v).title isEqualToString:title];
  }));
}

NSStatusBarButton *status_button() {
  for (NSWindow *win in NSApp.windows)
    if (NSView *v = find_view(win.contentView, [](NSView *x) { return [x isKindOfClass:NSStatusBarButton.class]; }))
      return static_cast<NSStatusBarButton *>(v);
  return nil;
}

NSData *png_bytes(int size) {
  NSBitmapImageRep *rep = [[NSBitmapImageRep alloc] initWithBitmapDataPlanes:nullptr
                                                                  pixelsWide:size
                                                                  pixelsHigh:size
                                                               bitsPerSample:8
                                                             samplesPerPixel:4
                                                                    hasAlpha:YES
                                                                    isPlanar:NO
                                                              colorSpaceName:NSDeviceRGBColorSpace
                                                                 bytesPerRow:0
                                                                bitsPerPixel:0];
  return [rep representationUsingType:NSBitmapImageFileTypePNG properties:@{}];
}

// ---- loopback HTTP server ----

struct Server {
  int fd = -1;
  int port = 0;
  std::atomic<bool> stop{false};

  static std::string handle(const std::string &req) {
    std::string line = req.substr(0, req.find("\r\n"));
    size_t sp = line.find(' ');
    std::string method = line.substr(0, sp);
    std::string path = line.substr(sp + 1, line.find(' ', sp + 1) - sp - 1);
    std::string body = req.find("\r\n\r\n") != std::string::npos ? req.substr(req.find("\r\n\r\n") + 4) : "";
    auto header = [&](const std::string &name) {
      std::string lower = req;
      for (char &c : lower) c = static_cast<char>(tolower(static_cast<unsigned char>(c)));
      size_t at = lower.find("\r\n" + name + ":");
      if (at == std::string::npos) return std::string();
      size_t start = at + 3 + name.size();
      std::string v = req.substr(start, req.find("\r\n", start) - start);
      while (!v.empty() && v[0] == ' ') v.erase(0, 1);
      return v;
    };
    auto reply = [](int status, const std::string &extra, const std::string &b) {
      return "HTTP/1.1 " + std::to_string(status) + " X\r\nConnection: close\r\nContent-Length: " +
             std::to_string(b.size()) + "\r\n" + extra + "\r\n" + b;
    };
    if (path == "/data") return reply(200, "Content-Type: application/json\r\n", R"({"hello":"tureen"})");
    if (path == "/moved") return reply(302, "Location: /data\r\n", "");
    if (path == "/big") return reply(200, "", std::string(5000, 'x'));
    if (path == "/cookie") return reply(200, "Set-Cookie: session=secret; Path=/\r\n", "set");
    if (path == "/echo") return reply(200, "", method + " " + body + " " + header("x-test") + " [" + header("cookie") + "]");
    if (path == "/slow") {
      std::this_thread::sleep_for(std::chrono::seconds(3));
      return reply(200, "", "late");
    }
    return reply(404, "", "");
  }

  void start() {
    fd = socket(AF_INET, SOCK_STREAM, 0);
    int one = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    CHECK(bind(fd, reinterpret_cast<sockaddr *>(&a), sizeof a) == 0);
    socklen_t len = sizeof a;
    getsockname(fd, reinterpret_cast<sockaddr *>(&a), &len);
    port = ntohs(a.sin_port);
    CHECK(listen(fd, 16) == 0);
    // The thread is detached: a blocked accept() is not woken on macOS.
    std::thread([this] {
      while (!stop) {
        int c = accept(fd, nullptr, nullptr);
        if (c < 0) continue;
        std::thread([c] {
          std::string req;
          char buf[4096];
          while (true) {
            ssize_t n = read(c, buf, sizeof buf);
            if (n <= 0) break;
            req.append(buf, static_cast<size_t>(n));
            size_t head = req.find("\r\n\r\n");
            if (head == std::string::npos) continue;
            size_t cl = req.find("Content-Length: ");
            size_t want = cl != std::string::npos && cl < head ? std::stoul(req.substr(cl + 16)) : 0;
            if (req.size() >= head + 4 + want) break;
          }
          std::string out = handle(req);
          (void)write(c, out.data(), out.size());
          close(c);
        }).detach();
      }
    }).detach();
  }
};

Server *g_server = nullptr;

struct HttpResult {
  int calls = 0;
  tureen_status st = TUREEN_ERROR;
  int status = 0;
  std::string headers, body, error;
};

void http_done(void *ctx, tureen_status st, int status, const char *headers, const uint8_t *body, size_t len,
               const char *error) {
  auto *r = static_cast<HttpResult *>(ctx);
  r->calls++;
  r->st = st;
  r->status = status;
  r->headers = headers ? headers : "";
  r->body.assign(reinterpret_cast<const char *>(body), len);
  r->error = error ? error : "";
}

HttpResult fetch(const std::string &path, const char *method = "GET", const char *headers = nullptr,
                 const std::string &body = "", size_t max_bytes = 1 << 20, uint32_t timeout_ms = 5000) {
  HttpResult r;
  std::string url = "http://127.0.0.1:" + std::to_string(g_server->port) + path;
  tureen_http_request req{};
  req.method = method;
  req.url = url.c_str();
  req.headers = headers;
  req.body = reinterpret_cast<const uint8_t *>(body.data());
  req.body_len = body.size();
  req.timeout_ms = timeout_ms;
  req.max_bytes = max_bytes;
  CHECK(tureen_pal_http_request(&req, http_done, &r) != 0);
  CHECK(spin([&] { return r.calls > 0; }, 10));
  settle(0.1);
  CHECK_EQ(r.calls, 1);
  if (r.st != TUREEN_OK && !r.error.empty()) std::printf("  %s: %s\n", path.c_str(), r.error.c_str());
  return r;
}

bool contains(const std::string &s, const std::string &part) { return s.find(part) != std::string::npos; }

}  // namespace

TEST(window_visibility) {
  tureen_window_desc d{};
  d.title = "hidden";
  d.width = 320;
  d.height = 240;
  d.url = "tureen://app/index.html";
  d.hidden = 1;
  tureen_window *w = nullptr;
  CHECK(tureen_pal_window_create(&d, &w) == TUREEN_OK);
  settle(0.3);
  CHECK(!w->win.isVisible);
  CHECK(tureen_pal_window_set_visible(w, 1) == TUREEN_OK);
  CHECK(spin([&] { return w->win.isVisible; }, 5));
  CHECK(tureen_pal_window_set_visible(w, 0) == TUREEN_OK);
  CHECK(spin([&] { return !w->win.isVisible; }, 5));
  int width = 0, height = 0;
  CHECK(tureen_pal_window_get_size(w, &width, &height) == TUREEN_OK && width == 320 && height == 240);
  CHECK(tureen_pal_window_focus(w) == TUREEN_OK);
  CHECK(spin([&] { return w->win.isVisible; }, 5));
  CHECK(tureen_pal_window_close(w) == TUREEN_OK);
  [g_w->win makeKeyAndOrderFront:nil];  // the later tests use the main window
  settle(0.2);
}

TEST(clipboard) {
  std::string text = "copied \xe2\x9c\x93";
  CHECK(tureen_pal_clipboard_write(TUREEN_CLIP_TEXT, reinterpret_cast<const uint8_t *>(text.data()), text.size(),
                                   nullptr) == TUREEN_OK);
  std::string got;
  auto read = [&](tureen_clip_kind kind) {
    got = "<none>";
    CHECK(tureen_pal_clipboard_read(
              kind, [](void *c, tureen_status st, const uint8_t *d, size_t n) {
                *static_cast<std::string *>(c) = st == TUREEN_OK ? std::string(reinterpret_cast<const char *>(d), n)
                                                                 : "<error>";
              },
              &got) == TUREEN_OK);
    spin([&] { return got != "<none>"; }, 2);
    return got;
  };
  CHECK_EQ(read(TUREEN_CLIP_TEXT), text);
  std::string html = "<b>bold</b>";
  CHECK(tureen_pal_clipboard_write(TUREEN_CLIP_HTML, reinterpret_cast<const uint8_t *>(html.data()), html.size(),
                                   "bold") == TUREEN_OK);
  CHECK_EQ(read(TUREEN_CLIP_HTML), html);
  CHECK_EQ(read(TUREEN_CLIP_TEXT), std::string("bold"));
  NSData *png = png_bytes(16);
  CHECK(tureen_pal_clipboard_write(TUREEN_CLIP_PNG, static_cast<const uint8_t *>(png.bytes), png.length, nullptr) ==
        TUREEN_OK);
  CHECK(read(TUREEN_CLIP_PNG).rfind("\x89PNG", 0) == 0);
  CHECK_EQ(read(TUREEN_CLIP_TEXT), std::string());
  // TIFF only (as screenshots put it): read back as PNG.
  NSBitmapImageRep *rep = [NSBitmapImageRep imageRepWithData:png];
  [NSPasteboard.generalPasteboard clearContents];
  [NSPasteboard.generalPasteboard setData:rep.TIFFRepresentation forType:NSPasteboardTypeTIFF];
  CHECK(read(TUREEN_CLIP_PNG).rfind("\x89PNG", 0) == 0);
  CHECK(tureen_pal_clipboard_write(TUREEN_CLIP_TEXT, nullptr, 1, nullptr) == TUREEN_INVALID_ARGUMENT);
}

TEST(shell_open_refuses_programs) {
  // Nothing here may launch anything: every call must be refused.
  CHECK(tureen_pal_open_uri("file:///bin/ls") == TUREEN_INVALID_ARGUMENT);
  CHECK(tureen_pal_open_uri("file:///System/Applications/Calculator.app") == TUREEN_INVALID_ARGUMENT);
  CHECK(tureen_pal_open_uri("file:///System/Applications/Calculator.app/") == TUREEN_INVALID_ARGUMENT);
  std::string script = g_tmp + "/run.command";
  [@"#!/bin/sh\n" writeToFile:@(script.c_str()) atomically:YES encoding:NSUTF8StringEncoding error:nil];
  CHECK(tureen_pal_open_uri(("file://" + script).c_str()) == TUREEN_INVALID_ARGUMENT);
  std::string link = g_tmp + "/ls-link.txt";
  symlink("/bin/ls", link.c_str());
  CHECK(tureen_pal_open_uri(("file://" + link).c_str()) == TUREEN_INVALID_ARGUMENT);
  CHECK(tureen_pal_open_uri(("file://" + g_tmp + "/missing.txt").c_str()) == TUREEN_INVALID_ARGUMENT);
  CHECK(tureen_pal_open_uri("javascript:alert(1)") == TUREEN_INVALID_ARGUMENT);
  CHECK(tureen_pal_open_uri("x-apple.systempreferences:") == TUREEN_INVALID_ARGUMENT);
  CHECK(tureen_pal_open_uri("") == TUREEN_INVALID_ARGUMENT);
}

TEST(notifications_unbundled) {
  // A bare executable has no bundle: UNUserNotificationCenter is not used.
  CHECK_EQ(tureen_pal_notification_state(), -1);
  uint64_t id = 0;
  CHECK(tureen_pal_notification_show("Build finished", "0 errors", &id) == TUREEN_UNSUPPORTED);
}

TEST(window_menu_and_key_equivalents) {
  tureen_menu_item file_items[] = {
      {"kitchen", "Kitchen sink", 1, -1, "Ctrl+Shift+K", nullptr, 0},
      {nullptr, "-", 1, -1, nullptr, nullptr, 0},
      {"off", "Disabled", 0, -1, "F5", nullptr, 0},
  };
  tureen_menu_item view_items[] = {{"dark", "Dark", 1, 1, "Alt+Cmd+D", nullptr, 0}};
  tureen_menu_item bar[] = {
      {nullptr, "_File", 1, -1, nullptr, file_items, 3},
      {nullptr, "View", 1, -1, nullptr, view_items, 1},
  };
  CHECK(tureen_pal_window_set_menu(g_w, bar, 2) == TUREEN_OK);
  NSMenu *main = NSApp.mainMenu;
  CHECK(main == g_w->menu);
  CHECK_EQ(main.numberOfItems, 3);  // application menu, File, View
  CHECK([[main itemAtIndex:0].submenu itemWithTitle:@"Quit test_pal_cocoa"] != nil);
  NSMenu *file = [main itemAtIndex:1].submenu;
  CHECK([[main itemAtIndex:1].title isEqualToString:@"File"]);
  NSMenuItem *kitchen = [file itemAtIndex:0];
  CHECK([kitchen.keyEquivalent isEqualToString:@"K"]);
  CHECK(kitchen.keyEquivalentModifierMask == (NSEventModifierFlagCommand | NSEventModifierFlagShift));
  CHECK([file itemAtIndex:1].isSeparatorItem);
  CHECK(![file itemAtIndex:2].enabled);
  CHECK([[file itemAtIndex:2].keyEquivalent characterAtIndex:0] == NSF5FunctionKey);
  NSMenuItem *dark = [[main itemAtIndex:2].submenu itemAtIndex:0];
  CHECK(dark.state == NSControlStateValueOn);
  CHECK(dark.keyEquivalentModifierMask == (NSEventModifierFlagCommand | NSEventModifierFlagOption));
  // Cmd+Shift+K goes to the window menu.
  g_menu.clear();
  NSEvent *key = [NSEvent keyEventWithType:NSEventTypeKeyDown
                                  location:NSZeroPoint
                             modifierFlags:NSEventModifierFlagCommand | NSEventModifierFlagShift
                                 timestamp:0
                              windowNumber:g_w->win.windowNumber
                                   context:nil
                                characters:@"K"
               charactersIgnoringModifiers:@"K"
                                 isARepeat:NO
                                   keyCode:40];
  CHECK([main performKeyEquivalent:key]);
  settle(0.1);
  CHECK(g_menu.size() == 1 && g_menu[0].first == g_w && g_menu[0].second == "kitchen");
  [[main itemAtIndex:2].submenu performActionForItemAtIndex:0];
  CHECK(g_menu.size() == 2 && g_menu[1].second == "dark");
  // An empty menu leaves only the application menu.
  CHECK(tureen_pal_window_set_menu(g_w, nullptr, 0) == TUREEN_OK);
  CHECK_EQ(NSApp.mainMenu.numberOfItems, 1);
  CHECK(tureen_pal_window_set_menu(g_w, nullptr, 1) == TUREEN_INVALID_ARGUMENT);
}

TEST(popup_menu) {
  tureen_menu_item items[] = {{"copy", "Copy", 1, -1, nullptr, nullptr, 0}, {"paste", "Paste", 1, -1, nullptr, nullptr, 0}};
  for (int pick : {1, 0, -1}) {
    std::string choice = "<none>";
    g_pick = pick;
    CHECK(tureen_pal_window_popup_menu(
              g_w, items, 2,
              [](void *c, tureen_status st, const char *id) {
                *static_cast<std::string *>(c) = st == TUREEN_OK ? id : "<error>";
              },
              &choice) == TUREEN_OK);
    CHECK(spin([&] { return choice != "<none>"; }, 10));
    CHECK_EQ(choice, std::string(pick == 1 ? "paste" : pick == 0 ? "copy" : ""));
    g_pick = -2;
  }
}

TEST(message_dialogs) {
  struct Answer {
    int calls = 0;
    tureen_status st = TUREEN_ERROR;
    int answer = -1;
  };
  auto done = [](void *c, tureen_status st, int answer) {
    auto *a = static_cast<Answer *>(c);
    a->calls++;
    a->st = st;
    a->answer = answer;
  };
  for (NSString *button in @[ @"Yes", @"No" ]) {
    Answer a;
    CHECK(tureen_pal_dialog_message(g_w, "Tureen confirm", "Proceed?", TUREEN_MESSAGE_INFO, 1, done, &a) == TUREEN_OK);
    CHECK(spin([] { return g_w->win.attachedSheet != nil; }, 5));
    NSButton *b = sheet_button(g_w->win.attachedSheet, button);
    CHECK(b != nil);
    [b performClick:nil];
    CHECK(spin([&] { return a.calls > 0; }, 5));
    CHECK(a.st == TUREEN_OK);
    CHECK_EQ(a.answer, [button isEqualToString:@"Yes"] ? 1 : 0);
    spin([] { return g_w->win.attachedSheet == nil; }, 5);
  }
  Answer m;
  CHECK(tureen_pal_dialog_message(g_w, nullptr, "Hello", TUREEN_MESSAGE_ERROR, 0, done, &m) == TUREEN_OK);
  CHECK(spin([] { return g_w->win.attachedSheet != nil; }, 5));
  [sheet_button(g_w->win.attachedSheet, @"OK") performClick:nil];
  CHECK(spin([&] { return m.calls > 0; }, 5));
  CHECK(m.st == TUREEN_OK && m.answer == 1);
  spin([] { return g_w->win.attachedSheet == nil; }, 5);
}

TEST(file_dialogs) {
  struct Picked {
    int calls = 0;
    tureen_status st = TUREEN_ERROR;
    std::vector<std::string> paths;
  };
  auto done = [](void *c, tureen_status st, const char *const *paths, size_t n) {
    auto *p = static_cast<Picked *>(c);
    p->calls++;
    p->st = st;
    p->paths.assign(paths, paths + n);
  };
  // The system panels run out of process: ok: is not implemented on them,
  // so the test checks the panel set-up, cancels with cancel: and confirms
  // by ending the sheet with NSModalResponseOK. Choosing a file in the real
  // panel is not covered.
  auto run = [&](tureen_file_dialog d, NSModalResponse response, void (^inspect)(NSSavePanel *)) {
    Picked p;
    CHECK(tureen_pal_dialog_file(g_w, &d, done, &p) == TUREEN_OK);
    CHECK(spin([] { return g_w->win.attachedSheet != nil; }, 10));
    NSWindow *sheet = g_w->win.attachedSheet;
    CHECK([sheet isKindOfClass:NSSavePanel.class]);
    settle(0.5);  // the panel loads the folder
    if ([sheet isKindOfClass:NSSavePanel.class]) {
      inspect(static_cast<NSSavePanel *>(sheet));
      if (response == NSModalResponseCancel)
        [NSApp sendAction:@selector(cancel:) to:sheet from:nil];
      else
        [g_w->win endSheet:sheet returnCode:response];
    }
    CHECK(spin([&] { return p.calls > 0; }, 10));
    spin([] { return g_w->win.attachedSheet == nil; }, 5);
    return p;
  };
  const char *const exts[] = {"txt"};
  tureen_file_filter filter{"Text", exts, 1};
  tureen_file_dialog open{};
  open.mode = TUREEN_DIALOG_OPEN_FILE;
  open.title = "Tureen open";
  open.default_path = g_tmp.c_str();
  open.filters = &filter;
  open.filter_count = 1;
  Picked cancelled = run(open, NSModalResponseCancel, ^(NSSavePanel *panel) {
    CHECK([panel isKindOfClass:NSOpenPanel.class]);
    CHECK([panel.message isEqualToString:@"Tureen open"]);
    CHECK([panel.allowedContentTypes containsObject:[UTType typeWithFilenameExtension:@"txt"]]);
    CHECK(panel.directoryURL.path.length > 0);
    std::printf("  open panel folder: %s\n", panel.directoryURL.path.UTF8String);
  });
  CHECK_EQ(cancelled.calls, 1);
  CHECK(cancelled.st == TUREEN_OK && cancelled.paths.empty());
  std::string folder = g_tmp + "/folder";
  std::filesystem::create_directories(folder);
  tureen_file_dialog dir{};
  dir.mode = TUREEN_DIALOG_OPEN_FOLDER;
  dir.default_path = folder.c_str();
  Picked picked = run(dir, NSModalResponseOK, ^(NSSavePanel *panel) {
    CHECK(static_cast<NSOpenPanel *>(panel).canChooseDirectories);
    CHECK(!static_cast<NSOpenPanel *>(panel).canChooseFiles);
  });
  CHECK_EQ(picked.calls, 1);
  CHECK(picked.st == TUREEN_OK);
  for (auto &path : picked.paths) std::printf("  folder dialog: %s\n", path.c_str());
  tureen_file_dialog save{};
  save.mode = TUREEN_DIALOG_SAVE;
  save.title = "Tureen save";
  save.default_path = g_tmp.c_str();
  save.default_name = "saved.txt";
  Picked saved = run(save, NSModalResponseOK, ^(NSSavePanel *panel) {
    CHECK(![panel isKindOfClass:NSOpenPanel.class]);
    CHECK([panel.nameFieldStringValue isEqualToString:@"saved.txt"]);
  });
  CHECK_EQ(saved.calls, 1);
  CHECK(saved.st == TUREEN_OK);
  if (!saved.paths.empty()) std::printf("  saved: %s\n", saved.paths[0].c_str());
}

TEST(dialogs_fail_when_the_window_closes) {
  tureen_window *w = open_window("closing");
  int calls = 0;
  tureen_status st = TUREEN_OK;
  struct Ctx {
    int *calls;
    tureen_status *st;
  } ctx{&calls, &st};
  CHECK(tureen_pal_dialog_message(
            w, "Bye", "Closing", TUREEN_MESSAGE_INFO, 1,
            [](void *c, tureen_status s, int) {
              auto *x = static_cast<Ctx *>(c);
              (*x->calls)++;
              *x->st = s;
            },
            &ctx) == TUREEN_OK);
  CHECK(spin([&] { return w->win.attachedSheet != nil; }, 5));
  CHECK(tureen_pal_window_close(w) == TUREEN_OK);
  settle(0.5);
  CHECK_EQ(calls, 1);
  CHECK(st == TUREEN_ERROR);
}

TEST(file_drops) {
  NSPasteboard *pb = [NSPasteboard pasteboardWithUniqueName];
  [pb clearContents];
  std::string a = g_tmp + "/a.txt", b = g_tmp + "/b c.txt";
  [@"a" writeToFile:@(a.c_str()) atomically:YES encoding:NSUTF8StringEncoding error:nil];
  [@"b" writeToFile:@(b.c_str()) atomically:YES encoding:NSUTF8StringEncoding error:nil];
  [pb writeObjects:@[ [NSURL fileURLWithPath:@(a.c_str())], [NSURL fileURLWithPath:@(b.c_str())] ]];
  FakeDrag *drag = [FakeDrag new];
  drag.draggingPasteboard = pb;
  id<NSDraggingInfo> info = (id<NSDraggingInfo>)drag;
  CHECK([g_w->view tureenDroppedFiles:info] == nil);  // not enabled: WebKit handles the drag
  CHECK(tureen_pal_window_set_drop(g_w, 1) == TUREEN_OK);
  CHECK([g_w->view draggingEntered:info] == NSDragOperationCopy);
  CHECK([g_w->view prepareForDragOperation:info]);
  g_drops.clear();
  CHECK([g_w->view performDragOperation:info]);
  CHECK(g_drops.size() == 1 && g_drops[0] == (std::vector<std::string>{a, b}));
  // Text drags are not file drops.
  NSPasteboard *text = [NSPasteboard pasteboardWithUniqueName];
  [text clearContents];
  [text setString:@"hello" forType:NSPasteboardTypeString];
  drag.draggingPasteboard = text;
  CHECK([g_w->view tureenDroppedFiles:info] == nil);
  drag.draggingPasteboard = pb;
  CHECK(tureen_pal_window_set_drop(g_w, 0) == TUREEN_OK);
  CHECK([g_w->view tureenDroppedFiles:info] == nil);
  [pb releaseGlobally];
  [text releaseGlobally];
}

TEST(tray) {
  NSData *png = png_bytes(16);
  tureen_menu_item items[] = {{"show", "Show", 1, -1, nullptr, nullptr, 0},
                              {nullptr, "-", 1, -1, nullptr, nullptr, 0},
                              {"bye", "Bye", 1, -1, nullptr, nullptr, 0}};
  CHECK(tureen_pal_tray_set("Tureen tray", static_cast<const uint8_t *>(png.bytes), png.length, items, 3) == TUREEN_OK);
  NSStatusBarButton *button = status_button();
  CHECK(button != nil);
  if (!button) return;
  CHECK([button.toolTip isEqualToString:@"Tureen tray"]);
  CHECK(button.image != nil && button.image.size.height == 18);
  g_menu.clear();
  g_tray_clicks = 0;
  g_pick = 2;
  [button performClick:nil];
  CHECK(spin([] { return !g_menu.empty(); }, 10));
  g_pick = -2;
  CHECK_EQ(g_tray_clicks, 1);
  CHECK(g_menu.size() == 1 && g_menu[0].first == nullptr && g_menu[0].second == "bye");
  // No icon: the current one stays; no items: a click only reports itself.
  CHECK(tureen_pal_tray_set("Updated", nullptr, 0, nullptr, 0) == TUREEN_OK);
  CHECK(status_button().image != nil && [status_button().toolTip isEqualToString:@"Updated"]);
  [status_button() performClick:nil];
  settle(0.2);
  CHECK_EQ(g_tray_clicks, 2);
  CHECK(tureen_pal_tray_set("Bad", reinterpret_cast<const uint8_t *>("not a png"), 9, nullptr, 0) ==
        TUREEN_INVALID_ARGUMENT);
  CHECK(tureen_pal_tray_remove() == TUREEN_OK);
  // AppKit may keep the status bar window object for a while; it must be
  // gone or hidden.
  bool gone = spin(
      [] {
        @autoreleasepool {
          NSStatusBarButton *b = status_button();
          return b == nil || b.window == nil || !b.window.visible;
        }
      },
      3);
  if (!gone) std::printf("  status window still visible: %s\n", status_button().window.description.UTF8String);
  CHECK(gone);
  CHECK(tureen_pal_tray_remove() == TUREEN_OK);
}

TEST(http) {
  HttpResult r = fetch("/data");
  CHECK(r.st == TUREEN_OK && r.status == 200);
  CHECK(contains(r.headers, "Content-Type: application/json\n"));
  CHECK_EQ(r.body, std::string(R"({"hello":"tureen"})"));
  // Redirects are not followed: the core checks the target first.
  r = fetch("/moved");
  CHECK(r.st == TUREEN_OK && r.status == 302 && contains(r.headers, "Location: /data\n"));
  r = fetch("/big", "GET", nullptr, "", 1000);
  CHECK(r.st == TUREEN_ERROR && contains(r.error, "larger"));
  r = fetch("/slow", "GET", nullptr, "", 1000, 300);
  CHECK(r.st == TUREEN_ERROR && r.error == "timed out");
  r = fetch("/echo", "POST", "X-Test: 1\n", "ping");
  CHECK(r.st == TUREEN_OK && r.body == "POST ping 1 []");
  // No cookie jar: a cookie the server sets is not sent back.
  r = fetch("/cookie");
  CHECK(r.st == TUREEN_OK && contains(r.headers, "session=secret"));
  r = fetch("/echo");
  CHECK(r.st == TUREEN_OK && r.body == "GET   []");
  // Cancel: done still runs once, with an error.
  HttpResult c;
  std::string url = "http://127.0.0.1:" + std::to_string(g_server->port) + "/slow";
  tureen_http_request req{};
  req.method = "GET";
  req.url = url.c_str();
  req.timeout_ms = 10000;
  req.max_bytes = 1000;
  uint64_t h = tureen_pal_http_request(&req, http_done, &c);
  CHECK(h != 0);
  tureen_pal_http_cancel(h);
  CHECK(spin([&] { return c.calls > 0; }, 5));
  settle(0.2);
  CHECK(c.calls == 1 && c.st == TUREEN_ERROR);
  req.url = "not a url";
  CHECK(tureen_pal_http_request(&req, http_done, &c) == 0);
}

int main() {
  @autoreleasepool {
    signal(SIGPIPE, SIG_IGN);  // the server writes to clients that gave up
    std::error_code ec;
    g_tmp = std::filesystem::canonical(std::filesystem::temp_directory_path(), ec).string() + "/tureen-pal-cocoa-" +
            std::to_string(getpid());
    std::filesystem::create_directories(g_tmp);
    tureen_pal_callbacks cb{};
    cb.on_message = on_message;
    cb.on_scheme = on_scheme;
    cb.on_navigate = on_navigate;
    cb.on_close = on_close;
    cb.on_document = on_document;
    if (tureen_pal_init(&cb) != TUREEN_OK || tureen_pal_scheme_register("tureen") != TUREEN_OK) return 1;
    tureen_pal_module_callbacks mcb{};
    mcb.on_menu = [](void *, tureen_window *w, const char *id) { g_menu.emplace_back(w, id); };
    mcb.on_drop = [](void *, tureen_window *, const char *const *paths, size_t n) {
      g_drops.emplace_back(paths, paths + n);
    };
    mcb.on_tray_click = [](void *) { g_tray_clicks++; };
    tureen_pal_set_module_callbacks(&mcb);
    [NSApp finishLaunching];
    [[NSNotificationCenter defaultCenter] addObserverForName:NSMenuDidBeginTrackingNotification
                                                      object:nil
                                                       queue:nil
                                                  usingBlock:^(NSNotification *n) {
                                                    if (g_pick == -2) return;
                                                    int pick = g_pick;
                                                    NSMenu *menu = n.object;
                                                    NSTimer *t = [NSTimer
                                                        timerWithTimeInterval:0.3
                                                                      repeats:NO
                                                                        block:^(NSTimer *) {
                                                                          if (pick >= 0)
                                                                            [menu performActionForItemAtIndex:pick];
                                                                          [menu cancelTracking];
                                                                        }];
                                                    [NSRunLoop.currentRunLoop addTimer:t forMode:NSRunLoopCommonModes];
                                                  }];
    Server server;
    server.start();
    g_server = &server;
    g_w = open_window("pal test");
    [NSApp activateIgnoringOtherApps:YES];
    [g_w->win makeKeyAndOrderFront:nil];
    settle(0.5);
    int rc = check::run_all();
    tureen_pal_window_close(g_w);
    settle(0.2);
    std::filesystem::remove_all(g_tmp, ec);
    return rc;
  }
}
