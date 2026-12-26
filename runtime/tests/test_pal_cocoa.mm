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
#include <cctype>
#include <cmath>
#include <csignal>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <functional>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "check.h"
#include "pal_cocoa_internal.h"
#include "../src/pal/post_main.h"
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

// The PAL installs its own application delegate; this is its terminate method.
@protocol TureenAppTermination <NSObject>
- (NSApplicationTerminateReply)applicationShouldTerminate:(NSApplication *)sender;
@end

namespace {

tureen_window *g_w = nullptr;
std::vector<std::pair<tureen_window *, std::string>> g_menu;
std::vector<std::vector<std::string>> g_drops;
struct DragCall {
  std::string phase;
  std::vector<std::string> paths;
  int has_position = 0;
  int x = 0, y = 0;
};
std::vector<DragCall> g_drag_calls;

void record_drag(const char *phase, const char *const *paths, size_t count, int has_position, int x, int y) {
  DragCall c;
  c.phase = phase;
  for (size_t i = 0; i < count; i++) c.paths.emplace_back(paths[i] ? paths[i] : "");
  c.has_position = has_position;
  c.x = x;
  c.y = y;
  g_drag_calls.push_back(std::move(c));
}
std::vector<std::string> g_scheme_urls;
std::vector<std::pair<std::string, std::string>> g_scheme_ranges;  // url, Range
int g_tray_clicks = 0;
int g_pick = -2;  // menu item the next tracked menu activates; -1 dismisses, -2 leaves it alone
int g_closed = 0;
int g_close_requests = 0;
int g_close_allow = 1;
int g_quit_requests = 0;
int g_quit_allow = 1;
int g_moves = 0;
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

// A valid 1 s H.264 MP4, so WebKit's media loader issues byte ranges.
constexpr char kProbeMp4B64[] =
    R"mp4(AAAAIGZ0eXBpc29tAAACAGlzb21pc28yYXZjMW1wNDEAAARmbW9vdgAAAGxtdmhkAAAAAAAAAAAAAAAAAAAD6AAAA+gAAQAAAQAAAAAAAAAAAAAAAAEAAAAAAAAAAAAAAAAAAAABAAAAAAAAAAAAAAAAAABAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAgAAA5B0cmFrAAAAXHRraGQAAAADAAAAAAAAAAAAAAABAAAAAAAAA+gAAAAAAAAAAAAAAAAAAAAAAAEAAAAAAAAAAAAAAAAAAAABAAAAAAAAAAAAAAAAAABAAAAAAEAAAABAAAAAAAAkZWR0cwAAABxlbHN0AAAAAAAAAAEAAAPoAAAEAAABAAAAAAMIbWRpYQAAACBtZGhkAAAAAAAAAAAAAAAAAAAyAAAAMgBVxAAAAAAALWhkbHIAAAAAAAAAAHZpZGUAAAAAAAAAAAAAAABWaWRlb0hhbmRsZXIAAAACs21pbmYAAAAUdm1oZAAAAAEAAAAAAAAAAAAAACRkaW5mAAAAHGRyZWYAAAAAAAAAAQAAAAx1cmwgAAAAAQAAAnNzdGJsAAAAv3N0c2QAAAAAAAAAAQAAAK9hdmMxAAAAAAAAAAEAAAAAAAAAAAAAAAAAAAAAAEAAQABIAAAASAAAAAAAAAABFUxhdmM2My4yNC4xMDAgbGlieDI2NAAAAAAAAAAAAAAAGP//AAAANWF2Y0MBZAAK/+EAGGdkAAqs2UQmwEQAAAMABAAAAwDIPEiWWAEABmjr48siwP34+AAAAAAQcGFzcAAAAAEAAAABAAAAFGJ0cnQAAAAAAAAhUAAAAAAAAAAYc3R0cwAAAAAAAAABAAAAGQAAAgAAAAAUc3RzcwAAAAAAAAABAAAAAQAAANhjdHRzAAAAAAAAABkAAAABAAAEAAAAAAEAAAoAAAAAAQAABAAAAAABAAAAAAAAAAEAAAIAAAAAAQAACgAAAAABAAAEAAAAAAEAAAAAAAAAAQAAAgAAAAABAAAKAAAAAAEAAAQAAAAAAQAAAAAAAAABAAACAAAAAAEAAAoAAAAAAQAABAAAAAABAAAAAAAAAAEAAAIAAAAAAQAACgAAAAABAAAEAAAAAAEAAAAAAAAAAQAAAgAAAAABAAAKAAAAAAEAAAQAAAAAAQAAAAAAAAABAAACAAAAABxzdHNjAAAAAAAAAAEAAAABAAAAGQAAAAEAAAB4c3RzegAAAAAAAAAAAAAAGQAAAtYAAAAOAAAADAAAAAwAAAAMAAAAFAAAAA4AAAAMAAAADAAAABQAAAAOAAAADAAAAAwAAAAUAAAADgAAAAwAAAAMAAAAFAAAAA4AAAAMAAAADAAAABQAAAAOAAAADAAAAAwAAAAUc3RjbwAAAAAAAAABAAAElgAAAGJ1ZHRhAAAAWm1ldGEAAAAAAAAAIWhkbHIAAAAAAAAAAG1kaXJhcHBsAAAAAAAAAAAAAAAALWlsc3QAAAAlqXRvbwAAAB1kYXRhAAAAAQAAAABMYXZmNjMuMTYuMTAwAAAACGZyZWUAAAQybWRhdAAAAq4GBf//qtxF6b3m2Ui3lizYINkj7u94MjY0IC0gY29yZSAxNjUgcjMyMjIgYjM1NjA1YSAtIEguMjY0L01QRUctNCBBVkMgY29kZWMgLSBDb3B5bGVmdCAyMDAzLTIwMjUgLSBodHRwOi8vd3d3LnZpZGVvbGFuLm9yZy94MjY0Lmh0bWwgLSBvcHRpb25zOiBjYWJhYz0xIHJlZj0zIGRlYmxvY2s9MTowOjAgYW5hbHlzZT0weDM6MHgxMTMgbWU9aGV4IHN1Ym1lPTcgcHN5PTEgcHN5X3JkPTEuMDA6MC4wMCBtaXhlZF9yZWY9MSBtZV9yYW5nZT0xNiBjaHJvbWFfbWU9MSB0cmVsbGlzPTEgOHg4ZGN0PTEgY3FtPTAgZGVhZHpvbmU9MjEsMTEgZmFzdF9wc2tpcD0xIGNocm9tYV9xcF9vZmZzZXQ9LTIgdGhyZWFkcz0yIGxvb2thaGVhZF90aHJlYWRzPTEgc2xpY2VkX3RocmVhZHM9MCBucj0wIGRlY2ltYXRlPTEgaW50ZXJsYWNlZD0wIGJsdXJheV9jb21wYXQ9MCBjb25zdHJhaW5lZF9pbnRyYT0wIGJmcmFtZXM9MyBiX3B5cmFtaWQ9MiBiX2FkYXB0PTEgYl9iaWFzPTAgZGlyZWN0PTEgd2VpZ2h0Yj0xIG9wZW5fZ29wPTAgd2VpZ2h0cD0yIGtleWludD0yNTAga2V5aW50X21pbj0yNSBzY2VuZWN1dD00MCBpbnRyYV9yZWZyZXNoPTAgcmNfbG9va2FoZWFkPTQwIHJjPWNyZiBtYnRyZWU9MSBjcmY9MjMuMCBxY29tcD0wLjYwIHFwbWluPTAgcXBtYXg9NjkgcXBzdGVwPTQgaXBfcmF0aW89MS40MCBhcT0xOjEuMDAAgAAAACBliIQAO//+906/AptUwioDklcK6oO6CtinTyptBo37uQAAAApBmiRsQ7/+qZ00AAAACEGeQniF/wm5AAAACAGeYXRCvww4AAAACAGeY2pCvww5AAAAEEGaaEmoQWiZTAh3//6pnTUAAAAKQZ6GRREsL/8JuQAAAAgBnqV0Qr8MOQAAAAgBnqdqQr8MOAAAABBBmqxJqEFsmUwId//+qZ00AAAACkGeykUVLC//CbkAAAAIAZ7pdEK/DDgAAAAIAZ7rakK/DDgAAAAQQZrwSahBbJlMCG///qePiQAAAApBnw5FFSwv/wm5AAAACAGfLXRCvww5AAAACAGfL2pCvww4AAAAEEGbNEmoQWyZTAhn//6eLfAAAAAKQZ9SRRUsL/8JuQAAAAgBn3F0Qr8MOAAAAAgBn3NqQr8MOAAAABBBm3hJqEFsmUwIV//+OI3BAAAACkGflkUVLC//CbgAAAAIAZ+1dEK/DDkAAAAIAZ+3akK/DDk=)mp4";

std::string decode_base64(std::string_view in) {
  uint32_t buffer = 0;
  int bits = 0;
  std::string out;
  for (char c : in) {
    int v = c >= 'A' && c <= 'Z'   ? c - 'A'
            : c >= 'a' && c <= 'z' ? c - 'a' + 26
            : c >= '0' && c <= '9' ? c - '0' + 52
            : c == '+'             ? 62
            : c == '/'             ? 63
                                   : -1;
    if (v < 0) continue;
    buffer = ((buffer << 6) | static_cast<uint32_t>(v)) & 0xffffu;
    bits += 6;
    if (bits >= 8) {
      bits -= 8;
      out.push_back(static_cast<char>((buffer >> bits) & 0xff));
    }
  }
  return out;
}

void on_message(void *, tureen_window *, const char *, const uint8_t *, size_t, tureen_reply *r) {
  tureen_pal_reply(r, reinterpret_cast<const uint8_t *>("null"), 4);
}
void on_scheme(void *, tureen_window *, tureen_scheme_request *r) {
  const char *u = tureen_pal_scheme_url(r);
  std::string url = u ? u : "";
  const char *range = tureen_pal_scheme_header(r, "Range");
  g_scheme_urls.push_back(url);
  g_scheme_ranges.emplace_back(url, range ? range : "");
  if (url.find("video.html") != std::string::npos) {
    static const char kVideo[] =
        "<!doctype html><title>video</title><video src=\"tureen://app/mediaprobe.mp4\" autoplay muted></video>";
    tureen_pal_scheme_finish(r, 200, "text/html", nullptr, reinterpret_cast<const uint8_t *>(kVideo), sizeof kVideo - 1);
    return;
  }
  if (url.find("mediaprobe") != std::string::npos) {
    static const std::string mp4 = decode_base64(kProbeMp4B64);
    std::string headers = "Accept-Ranges: bytes\nContent-Length: " + std::to_string(mp4.size()) + "\n";
    tureen_pal_scheme_finish(r, 200, "video/mp4", headers.c_str(), reinterpret_cast<const uint8_t *>(mp4.data()),
                             mp4.size());
    return;
  }
  if (url.find("probe") != std::string::npos) {
    tureen_pal_scheme_finish(r, 200, "image/png", "Accept-Ranges: bytes\n", nullptr, 0);
    return;
  }
  static const char kPage[] = "<!doctype html><title>pal test</title><p>pal test</p>";
  tureen_pal_scheme_finish(r, 200, "text/html", nullptr, reinterpret_cast<const uint8_t *>(kPage), sizeof kPage - 1);
}
int on_navigate(void *, tureen_window *, const char *) { return 1; }
void on_close(void *, tureen_window *) { g_closed++; }
void on_document(void *, tureen_window *) {}
int on_close_request(void *, tureen_window *) {
  g_close_requests++;
  return g_close_allow;
}
int on_quit_request(void *) {
  g_quit_requests++;
  return g_quit_allow;
}
void on_window_geometry(void *, tureen_window *) { g_moves++; }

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
    if (path == "/page")
      return reply(200, "Content-Type: text/html\r\n",
                   "<!doctype html><title>dev origin</title>"
                   "<img src=\"tureen://app/devprobe.png\">"
                   "<video src=\"tureen://app/mediaprobe.mp4\" autoplay muted playsinline></video>");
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
      {"kitchen", "Kitchen sink", 1, -1, "Ctrl+Shift+K", nullptr, 0, nullptr},
      {nullptr, "-", 1, -1, nullptr, nullptr, 0, nullptr},
      {"off", "Disabled", 0, -1, "F5", nullptr, 0, nullptr},
  };
  tureen_menu_item view_items[] = {{"dark", "Dark", 1, 1, "Alt+Cmd+D", nullptr, 0, nullptr}};
  tureen_menu_item bar[] = {
      {nullptr, "_File", 1, -1, nullptr, file_items, 3, nullptr},
      {nullptr, "View", 1, -1, nullptr, view_items, 1, nullptr},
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

TEST(menu_roles_dispatch_and_dynamic_items) {
  tureen_menu_item edit_items[] = {
      {nullptr, "Undo", 1, -1, nullptr, nullptr, 0, "undo"},
      {nullptr, "Redo", 1, -1, nullptr, nullptr, 0, "redo"},
      {nullptr, "-", 1, -1, nullptr, nullptr, 0, nullptr},
      {nullptr, "Cut", 1, -1, nullptr, nullptr, 0, "cut"},
      {nullptr, "Copy", 1, -1, nullptr, nullptr, 0, "copy"},
      {nullptr, "Paste", 1, -1, nullptr, nullptr, 0, "paste"},
      {nullptr, "Select All", 1, -1, nullptr, nullptr, 0, "selectAll"},
  };
  tureen_menu_item bar[] = {{nullptr, "Edit", 1, -1, nullptr, edit_items, 7, nullptr}};
  CHECK(tureen_pal_window_set_menu(g_w, bar, 1) == TUREEN_OK);
  NSMenu *edit = [NSApp.mainMenu itemAtIndex:1].submenu;
  NSMenuItem *undo = [edit itemAtIndex:0], *redo = [edit itemAtIndex:1];
  NSMenuItem *cut = [edit itemAtIndex:3], *copy = [edit itemAtIndex:4], *paste = [edit itemAtIndex:5];
  NSMenuItem *all = [edit itemAtIndex:6];
  CHECK(undo.action == @selector(undo:) && undo.target == nil);
  CHECK(redo.action == @selector(redo:) && redo.target == nil);
  CHECK([undo.keyEquivalent isEqualToString:@"z"] && undo.keyEquivalentModifierMask == NSEventModifierFlagCommand);
  CHECK([redo.keyEquivalent isEqualToString:@"Z"]);
  CHECK(redo.keyEquivalentModifierMask == (NSEventModifierFlagCommand | NSEventModifierFlagShift));
  CHECK(cut.action == @selector(cut:) && [cut.keyEquivalent isEqualToString:@"x"]);
  CHECK(copy.action == @selector(copy:) && [copy.keyEquivalent isEqualToString:@"c"]);
  CHECK(paste.action == @selector(paste:) && [paste.keyEquivalent isEqualToString:@"v"]);
  CHECK(all.action == @selector(selectAll:) && [all.keyEquivalent isEqualToString:@"a"]);
  CHECK(copy.keyEquivalentModifierMask == NSEventModifierFlagCommand);

  // The selectors reach a focused text field through the responder chain.
  g_menu.clear();
  [g_w->win makeKeyAndOrderFront:nil];
  settle(0.1);
  NSTextView *text = [[NSTextView alloc] initWithFrame:NSMakeRect(0, 0, 200, 100)];
  [g_w->win.contentView addSubview:text];
  CHECK([g_w->win makeFirstResponder:text]);
  [text setString:@"hello"];
  [text selectAll:nil];
  [NSPasteboard.generalPasteboard clearContents];
  [NSApp sendAction:copy.action to:copy.target from:copy];
  CHECK([[NSPasteboard.generalPasteboard stringForType:NSPasteboardTypeString] isEqualToString:@"hello"]);
  [NSPasteboard.generalPasteboard clearContents];
  [NSPasteboard.generalPasteboard setString:@"pasted" forType:NSPasteboardTypeString];
  [text setSelectedRange:NSMakeRange(5, 0)];
  [NSApp sendAction:paste.action to:paste.target from:paste];
  CHECK([[text string] isEqualToString:@"hellopasted"]);
  // Role items have no id: they never reach the core click callback.
  CHECK(g_menu.empty());
  [g_w->win makeFirstResponder:g_w->view];
  [text removeFromSuperview];

  // Dynamic label, enabled and checked values apply on the next menu build.
  tureen_menu_item view1[] = {{"toggle", "Wrap", 1, 0, nullptr, nullptr, 0, nullptr}};
  tureen_menu_item bar1[] = {{nullptr, "View", 1, -1, nullptr, view1, 1, nullptr}};
  CHECK(tureen_pal_window_set_menu(g_w, bar1, 1) == TUREEN_OK);
  NSMenuItem *toggle = [[[NSApp.mainMenu itemAtIndex:1] submenu] itemAtIndex:0];
  CHECK([toggle.title isEqualToString:@"Wrap"] && toggle.enabled && toggle.state == NSControlStateValueOff);
  tureen_menu_item view2[] = {{"toggle", "Soft wrap", 0, 1, nullptr, nullptr, 0, nullptr}};
  tureen_menu_item bar2[] = {{nullptr, "View", 1, -1, nullptr, view2, 1, nullptr}};
  CHECK(tureen_pal_window_set_menu(g_w, bar2, 1) == TUREEN_OK);
  toggle = [[[NSApp.mainMenu itemAtIndex:1] submenu] itemAtIndex:0];
  CHECK([toggle.title isEqualToString:@"Soft wrap"] && !toggle.enabled && toggle.state == NSControlStateValueOn);

  // Open Recent: replacing the submenu keeps File and its other items.
  tureen_menu_item recent1[] = {{"r1", "one.txt", 1, -1, nullptr, nullptr, 0, nullptr}};
  tureen_menu_item file1[] = {{"recent", "Open Recent", 1, -1, nullptr, recent1, 1, nullptr},
                              {"save", "Save", 1, -1, "Ctrl+S", nullptr, 0, nullptr}};
  tureen_menu_item bar3[] = {{nullptr, "File", 1, -1, nullptr, file1, 2, nullptr}};
  CHECK(tureen_pal_window_set_menu(g_w, bar3, 1) == TUREEN_OK);
  NSMenu *file = [[NSApp.mainMenu itemAtIndex:1] submenu];
  CHECK([[file itemWithTitle:@"Open Recent"] submenu] != nil);
  CHECK([[[file itemWithTitle:@"Open Recent"] submenu] itemWithTitle:@"one.txt"] != nil);
  tureen_menu_item recent2[] = {{"r2", "two.txt", 1, -1, nullptr, nullptr, 0, nullptr}};
  tureen_menu_item file2[] = {{"recent", "Open Recent", 1, -1, nullptr, recent2, 1, nullptr},
                              {"save", "Save", 1, -1, "Ctrl+S", nullptr, 0, nullptr}};
  tureen_menu_item bar4[] = {{nullptr, "File", 1, -1, nullptr, file2, 2, nullptr}};
  CHECK(tureen_pal_window_set_menu(g_w, bar4, 1) == TUREEN_OK);
  file = [[NSApp.mainMenu itemAtIndex:1] submenu];
  CHECK([[[file itemWithTitle:@"Open Recent"] submenu] itemWithTitle:@"one.txt"] == nil);
  CHECK([[[file itemWithTitle:@"Open Recent"] submenu] itemWithTitle:@"two.txt"] != nil);
  CHECK([file itemWithTitle:@"Save"] != nil);
  CHECK(tureen_pal_window_set_menu(g_w, nullptr, 0) == TUREEN_OK);
}

TEST(menu_app_role_and_p4b_routing) {
  // The app role merges the caller's items with the standard ones and does
  // not prepend a second application menu, even when it is not first.
  tureen_menu_item app_items[] = {
      {"settings", "Settings...", 1, -1, "Cmd+,", nullptr, 0, nullptr},
      {nullptr, "Quit custom", 1, -1, nullptr, nullptr, 0, "quit"},
      {nullptr, "Hide test_pal_cocoa", 1, -1, nullptr, nullptr, 0, "hide"},
  };
  tureen_menu_item file_items[] = {{"x", "X", 1, -1, nullptr, nullptr, 0, nullptr}};
  tureen_menu_item bar[] = {
      {nullptr, "_File", 1, -1, nullptr, file_items, 1, nullptr},
      {nullptr, "TestApp", 1, -1, nullptr, app_items, 3, "app"},
  };
  CHECK(tureen_pal_window_set_menu(g_w, bar, 2) == TUREEN_OK);
  NSMenu *main = NSApp.mainMenu;
  CHECK_EQ(main.numberOfItems, 2);
  CHECK([[main itemAtIndex:0].title isEqualToString:@"TestApp"]);
  CHECK([[main itemAtIndex:1].title isEqualToString:@"File"]);
  NSMenu *app = [main itemAtIndex:0].submenu;
  NSMenuItem *settings = [app itemWithTitle:@"Settings..."];
  CHECK(settings != nil && settings.action == @selector(pick:) && settings.target != nil);
  CHECK([settings.keyEquivalent isEqualToString:@","]);
  CHECK(settings.keyEquivalentModifierMask == NSEventModifierFlagCommand);
  CHECK([app itemWithTitle:@"About test_pal_cocoa"] != nil);
  CHECK([app itemWithTitle:@"Services"] != nil);
  // The caller's quit and hide roles replace the standard ones instead of
  // duplicating them; neither emits a menu click.
  NSMenuItem *quit = [app itemWithTitle:@"Quit custom"];
  CHECK(quit != nil && quit.action == @selector(terminate:) && quit.target == NSApp);
  CHECK([app itemWithTitle:@"Quit test_pal_cocoa"] == nil);
  int quit_items = 0, hide_items = 0;
  for (NSMenuItem *item in app.itemArray) {
    if (item.action == @selector(terminate:)) quit_items++;
    if (item.action == @selector(hide:)) hide_items++;
  }
  CHECK_EQ(quit_items, 1);
  CHECK_EQ(hide_items, 1);

  // Role close and quit use the P4b gate selectors from any menu.
  tureen_menu_item gate_items[] = {{nullptr, "Close", 1, -1, nullptr, nullptr, 0, "close"},
                                   {nullptr, "Quit", 1, -1, nullptr, nullptr, 0, "quit"}};
  tureen_menu_item gate_bar[] = {{nullptr, "File", 1, -1, nullptr, gate_items, 2, nullptr}};
  CHECK(tureen_pal_window_set_menu(g_w, gate_bar, 1) == TUREEN_OK);
  NSMenu *file = [[NSApp.mainMenu itemAtIndex:1] submenu];
  NSMenuItem *close_item = [file itemAtIndex:0];
  CHECK(close_item.action == @selector(performClose:) && close_item.target == nil);
  CHECK([close_item.keyEquivalent isEqualToString:@"w"] &&
        close_item.keyEquivalentModifierMask == NSEventModifierFlagCommand);
  NSMenuItem *quit_item = [file itemAtIndex:1];
  CHECK(quit_item.action == @selector(terminate:) && quit_item.target == NSApp);
  CHECK([quit_item.keyEquivalent isEqualToString:@"q"] &&
        quit_item.keyEquivalentModifierMask == NSEventModifierFlagCommand);
  CHECK(tureen_pal_window_set_menu(g_w, nullptr, 0) == TUREEN_OK);
}

// P4b: the native close button and Cmd+W ask windowShouldClose:, which calls
// the core callback; the app menu's Close item and Quit/terminate path exist.
TEST(window_close_request_gate) {
  tureen_menu_item file_items[] = {{"x", "X", 1, -1, nullptr, nullptr, 0, nullptr}};
  tureen_menu_item bar[] = {{nullptr, "_File", 1, -1, nullptr, file_items, 1, nullptr}};
  CHECK(tureen_pal_window_set_menu(g_w, bar, 1) == TUREEN_OK);
  NSMenu *app = [NSApp.mainMenu itemAtIndex:0].submenu;
  NSMenuItem *close_item = [app itemWithTitle:@"Close"];
  CHECK(close_item != nil);
  CHECK(close_item.action == @selector(performClose:));
  CHECK([close_item.keyEquivalent isEqualToString:@"w"]);
  CHECK(close_item.keyEquivalentModifierMask == NSEventModifierFlagCommand);
  NSMenuItem *quit = [app itemWithTitle:@"Quit test_pal_cocoa"];
  CHECK(quit != nil && quit.action == @selector(terminate:));

  tureen_window *w = open_window("close gate");
  CHECK(tureen_pal_window_focus(w) == TUREEN_OK);
  settle(0.1);
  g_close_allow = 0;
  g_close_requests = 0;
  int closed = g_closed;
  NSEvent *key = [NSEvent keyEventWithType:NSEventTypeKeyDown
                                  location:NSZeroPoint
                             modifierFlags:NSEventModifierFlagCommand
                                 timestamp:0
                              windowNumber:w->win.windowNumber
                                   context:nil
                                characters:@"w"
               charactersIgnoringModifiers:@"w"
                                 isARepeat:NO
                                   keyCode:13];
  CHECK([NSApp.mainMenu performKeyEquivalent:key]);
  settle(0.1);
  CHECK_EQ(g_close_requests, 1);
  CHECK(tureen_cocoa_known(w));
  CHECK(w->win.isVisible);
  // The close button uses the same delegate method.
  CHECK(![w->win.delegate windowShouldClose:w->win]);
  CHECK_EQ(g_close_requests, 2);
  CHECK(tureen_cocoa_known(w));
  // The runtime-decided close is final: it does not ask again.
  g_close_allow = 1;
  CHECK(tureen_pal_window_close(w) == TUREEN_OK);
  CHECK_EQ(g_closed, closed + 1);
  CHECK_EQ(g_close_requests, 2);

  // Terminate asks the core; a veto returns NSTerminateCancel.
  CHECK([(id)NSApp.delegate respondsToSelector:@selector(applicationShouldTerminate:)]);
  id<TureenAppTermination> app_delegate = (id<TureenAppTermination>)NSApp.delegate;
  g_quit_allow = 0;
  g_quit_requests = 0;
  CHECK([app_delegate applicationShouldTerminate:NSApp] == NSTerminateCancel);
  CHECK_EQ(g_quit_requests, 1);
  g_quit_allow = 1;
  CHECK([app_delegate applicationShouldTerminate:NSApp] == NSTerminateCancel);
  CHECK_EQ(g_quit_requests, 2);

  CHECK(tureen_pal_window_set_menu(g_w, nullptr, 0) == TUREEN_OK);
  [g_w->win makeKeyAndOrderFront:nil];
  settle(0.2);
}

TEST(popup_menu) {
  tureen_menu_item items[] = {{"copy", "Copy", 1, -1, nullptr, nullptr, 0, nullptr},
                              {"paste", "Paste", 1, -1, nullptr, nullptr, 0, nullptr}};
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
  g_drag_calls.clear();
  CHECK([g_w->view draggingEntered:info] == NSDragOperationCopy);
  CHECK([g_w->view draggingUpdated:info] == NSDragOperationCopy);
  [g_w->view draggingExited:info];
  CHECK(g_drag_calls.size() == 3);
  CHECK(g_drag_calls[0].phase == "enter" && g_drag_calls[0].paths == (std::vector<std::string>{a, b}));
  CHECK(g_drag_calls[1].phase == "over" && g_drag_calls[1].paths == (std::vector<std::string>{a, b}));
  CHECK(g_drag_calls[2].phase == "leave" && g_drag_calls[2].paths.empty());
  CHECK(g_drag_calls[0].has_position == 1);  // NSDraggingInfo reports a location
  CHECK([g_w->view prepareForDragOperation:info]);
  g_drops.clear();
  CHECK([g_w->view performDragOperation:info]);
  CHECK(g_drops.size() == 1 && g_drops[0] == (std::vector<std::string>{a, b}));
  // Text drags are not file drops.
  NSPasteboard *text = [NSPasteboard pasteboardWithUniqueName];
  [text clearContents];
  [text setString:@"hello" forType:NSPasteboardTypeString];
  drag.draggingPasteboard = text;
  g_drag_calls.clear();
  CHECK([g_w->view tureenDroppedFiles:info] == nil);
  CHECK(g_drag_calls.empty());
  drag.draggingPasteboard = pb;
  CHECK(tureen_pal_window_set_drop(g_w, 0) == TUREEN_OK);
  CHECK([g_w->view tureenDroppedFiles:info] == nil);
  [pb releaseGlobally];
  [text releaseGlobally];
}

TEST(system_accent_color) {
  char hex[8] = {};
  CHECK(tureen_pal_accent_color(hex, sizeof hex) == TUREEN_OK);
  CHECK(hex[0] == '#' && std::strlen(hex) == 7);
  for (size_t i = 1; i < 7; i++) CHECK(std::isxdigit(static_cast<unsigned char>(hex[i])) != 0);
  CHECK(tureen_pal_accent_color(nullptr, 8) == TUREEN_INVALID_ARGUMENT);
  CHECK(tureen_pal_accent_color(hex, 4) == TUREEN_INVALID_ARGUMENT);
}

TEST(shell_open_and_reveal_paths) {
  // The real NSWorkspace launch would leave Finder windows after this test
  // removes its temp directory. Suppress only the launch while the path
  // guards are under test; the real open/reveal gesture is UNVERIFIED.
  struct SuppressShellOpen {
    SuppressShellOpen() { tureen_cocoa_set_shell_open_enabled(0); }
    ~SuppressShellOpen() { tureen_cocoa_set_shell_open_enabled(1); }
  } no_shell;
  std::string folder = g_tmp + "/open-folder", doc = g_tmp + "/open.txt";
  [NSFileManager.defaultManager createDirectoryAtPath:@(folder.c_str()) withIntermediateDirectories:YES
                                           attributes:nil
                                                error:nil];
  [@"x" writeToFile:@(doc.c_str()) atomically:YES encoding:NSUTF8StringEncoding error:nil];
  CHECK(tureen_pal_open_path(folder.c_str()) == TUREEN_OK);
  CHECK(tureen_pal_reveal_path(doc.c_str()) == TUREEN_OK);
  // Programs, packages, missing and relative paths are refused.
  std::string script = g_tmp + "/open.command";
  [@"#!/bin/sh\n" writeToFile:@(script.c_str()) atomically:YES encoding:NSUTF8StringEncoding error:nil];
  CHECK(tureen_pal_open_path(script.c_str()) == TUREEN_INVALID_ARGUMENT);
  CHECK(tureen_pal_open_path("/bin/ls") == TUREEN_INVALID_ARGUMENT);
  CHECK(tureen_pal_open_path("/System/Applications/Calculator.app") == TUREEN_INVALID_ARGUMENT);
  CHECK(tureen_pal_open_path((g_tmp + "/missing.txt").c_str()) == TUREEN_INVALID_ARGUMENT);
  CHECK(tureen_pal_open_path("relative.txt") == TUREEN_INVALID_ARGUMENT);
  CHECK(tureen_pal_open_path("") == TUREEN_INVALID_ARGUMENT);
  CHECK(tureen_pal_reveal_path((g_tmp + "/missing.txt").c_str()) == TUREEN_INVALID_ARGUMENT);
  CHECK(tureen_pal_reveal_path("relative.txt") == TUREEN_INVALID_ARGUMENT);
  CHECK(tureen_pal_reveal_path("") == TUREEN_INVALID_ARGUMENT);
}

TEST(tray) {
  NSData *png = png_bytes(16);
  tureen_menu_item items[] = {{"show", "Show", 1, -1, nullptr, nullptr, 0, nullptr},
                              {nullptr, "-", 1, -1, nullptr, nullptr, 0, nullptr},
                              {"bye", "Bye", 1, -1, nullptr, nullptr, 0, nullptr}};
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

TEST(scheme_request_headers) {
  g_scheme_urls.clear();
  g_scheme_ranges.clear();
  const char *js =
      "fetch('tureen://app/range-probe.bin',{headers:{Range:'bytes=0-3'}}).catch(()=>{});";
  CHECK(tureen_pal_webview_eval(g_w, js, std::strlen(js)) == TUREEN_OK);
  bool got = spin(
      [] {
        for (const auto &r : g_scheme_ranges)
          if (r.first.find("range-probe") != std::string::npos) return true;
        return false;
      },
      10);
  CHECK(got);
  std::string range = "<none>";
  for (const auto &r : g_scheme_ranges)
    if (r.first.find("range-probe") != std::string::npos) range = r.second;
  std::printf("  request Range header: %s\n", range.c_str());
  CHECK_EQ(range, std::string("bytes=0-3"));
}

TEST(media_same_origin) {
  g_scheme_urls.clear();
  g_scheme_ranges.clear();
  tureen_window_desc d{};
  d.title = "video";
  d.width = 320;
  d.height = 240;
  d.url = "tureen://app/video.html";
  tureen_window *w = nullptr;
  CHECK(tureen_pal_window_create(&d, &w) == TUREEN_OK);
  bool got = spin(
      [] {
        for (const auto &u : g_scheme_urls)
          if (u.find("mediaprobe") != std::string::npos) return true;
        return false;
      },
      10);
  std::string range;
  for (const auto &r : g_scheme_ranges)
    if (r.first.find("mediaprobe") != std::string::npos && !r.second.empty()) range = r.second;
  std::printf("  same-origin media request: %s (range %s)\n", got ? "requested" : "blocked",
              range.empty() ? "<none>" : range.c_str());
  CHECK(got);
  // WebKit's media loader must reach the scheme handler with Range, which is
  // what makes seeking work without loading the whole file.
  CHECK(!range.empty());
  if (w) tureen_pal_window_close(w);
  settle(0.3);
  [g_w->win makeKeyAndOrderFront:nil];
}

// P5a: window chrome maps to AppKit; geometry getters/setters, maximize and
// preventOverflow work before and after the first show.
TEST(window_chrome) {
  tureen_window_desc d{};
  d.title = "chrome";
  d.width = 640;
  d.height = 480;
  d.url = "tureen://app/index.html";
  d.min_width = 500;
  d.min_height = 300;
  d.background_color = "#112233";
  d.title_bar_style = TUREEN_TITLE_BAR_OVERLAY;
  d.hidden_title = 1;
  d.theme = TUREEN_THEME_DARK;
  d.center = 1;
  d.prevent_overflow = 1;
  tureen_window *w = nullptr;
  CHECK(tureen_pal_window_create(&d, &w) == TUREEN_OK);
  CHECK(w != nullptr);
  if (!w) return;
  CHECK(spin([&] { return w->win.isVisible; }, 2));
  CHECK((w->win.styleMask & NSWindowStyleMaskFullSizeContentView) != 0);
  CHECK(w->win.titlebarAppearsTransparent);
  CHECK(w->win.titleVisibility == NSWindowTitleHidden);
  CHECK(NSEqualSizes(w->win.contentMinSize, NSMakeSize(500, 300)));
  CHECK([w->win.appearance.name isEqualToString:NSAppearanceNameDarkAqua]);
  // setTheme changes the window appearance after creation; system restores
  // inheritance from the app/OS.
  CHECK(tureen_pal_window_set_theme(w, TUREEN_THEME_LIGHT) == TUREEN_OK);
  CHECK([w->win.appearance.name isEqualToString:NSAppearanceNameAqua]);
  CHECK(tureen_pal_window_set_theme(w, TUREEN_THEME_SYSTEM) == TUREEN_OK);
  CHECK(w->win.appearance == nil);
  CHECK(tureen_pal_window_set_theme(w, TUREEN_THEME_DARK) == TUREEN_OK);
  CHECK([w->win.appearance.name isEqualToString:NSAppearanceNameDarkAqua]);
  CHECK(tureen_pal_window_set_theme(w, 99) == TUREEN_INVALID_ARGUMENT);
  NSColor *bg = [w->win.backgroundColor colorUsingColorSpace:NSColorSpace.sRGBColorSpace];
  CHECK(bg != nil);
  if (bg) {
    CHECK(std::fabs(bg.redComponent - 0x11 / 255.0) < 0.01);
    CHECK(std::fabs(bg.greenComponent - 0x22 / 255.0) < 0.01);
    CHECK(std::fabs(bg.blueComponent - 0x33 / 255.0) < 0.01);
  }
  // Center applies before the first show.
  NSRect visible = (w->win.screen ?: NSScreen.mainScreen).visibleFrame;
  CHECK(std::fabs(NSMidX(w->win.frame) - NSMidX(visible)) <= 2);
  // AppKit's center places the window slightly above the visible center.
  CHECK(std::fabs(NSMidY(w->win.frame) - NSMidY(visible)) <= visible.size.height * 0.2);
  // The desc size is the content size.
  int width = 0, height = 0;
  CHECK(tureen_pal_window_get_size(w, &width, &height) == TUREEN_OK);
  CHECK_EQ(width, 640);
  CHECK_EQ(height, 480);
  // Position round trip, in top-left screen coordinates.
  CHECK(tureen_pal_window_set_position(w, 100, 120) == TUREEN_OK);
  int x = -1, y = -1;
  CHECK(tureen_pal_window_get_position(w, &x, &y) == TUREEN_OK);
  CHECK_EQ(x, 100);
  CHECK_EQ(y, 120);
  // Maximize round trip; fullscreen and decorations are reported.
  int maximized = 0;
  CHECK(tureen_pal_window_get_maximized(w, &maximized) == TUREEN_OK);
  CHECK_EQ(maximized, 0);
  CHECK(tureen_pal_window_set_maximized(w, 1) == TUREEN_OK);
  CHECK(tureen_pal_window_get_maximized(w, &maximized) == TUREEN_OK);
  CHECK_EQ(maximized, 1);
  CHECK(tureen_pal_window_set_maximized(w, 0) == TUREEN_OK);
  CHECK(tureen_pal_window_get_maximized(w, &maximized) == TUREEN_OK);
  CHECK_EQ(maximized, 0);
  int fullscreen = 1, decorations = 0;
  CHECK(tureen_pal_window_get_fullscreen(w, &fullscreen) == TUREEN_OK);
  CHECK_EQ(fullscreen, 0);
  CHECK(tureen_pal_window_get_decorations(w, &decorations) == TUREEN_OK);
  CHECK_EQ(decorations, 1);
  // preventOverflow keeps the titlebar reachable when the window is moved
  // fully off-screen, but it does not force a large window's origin back to
  // the visible origin (see window_drag_large_frame_no_snap).
  auto titlebar_reachable = [&] {
    NSRect frame = w->win.frame;
    NSRect bar = NSMakeRect(frame.origin.x, NSMaxY(frame) - kTureenTitlebarStrip, frame.size.width,
                            kTureenTitlebarStrip);
    NSRect inter = NSIntersectionRect(bar, visible);
    return inter.size.width >= kTureenMinVisibleTitlebar - 1 && inter.size.height >= kTureenTitlebarStrip - 1;
  };
  CHECK(tureen_pal_window_set_position(w, -5000, -5000) == TUREEN_OK);
  CHECK(titlebar_reachable());
  // A direct move goes through windowDidMove:, which clamps too and reports
  // the geometry to the core.
  int moves = g_moves;
  [w->win setFrameOrigin:NSMakePoint(-4000, -4000)];
  settle(0.2);
  CHECK(g_moves > moves);
  CHECK(titlebar_reachable());
  // The work area is reported in top-left coordinates.
  int ax = 0, ay = 0, aw = 0, ah = 0;
  CHECK(tureen_pal_screen_work_area(0, 0, 640, 480, &ax, &ay, &aw, &ah) == TUREEN_OK);
  CHECK(aw > 0 && ah > 0);
  CHECK(tureen_pal_window_close(w) == TUREEN_OK);
  settle(0.2);

  // Visible title bar, no hidden title, light appearance.
  tureen_window_desc light{};  light.title = "light";
  light.width = 320;
  light.height = 240;
  light.url = "tureen://app/index.html";
  light.theme = TUREEN_THEME_LIGHT;
  light.center = 1;
  tureen_window *lw = nullptr;
  CHECK(tureen_pal_window_create(&light, &lw) == TUREEN_OK);
  if (lw) {
    CHECK((lw->win.styleMask & NSWindowStyleMaskFullSizeContentView) == 0);
    CHECK(!lw->win.titlebarAppearsTransparent);
    CHECK(lw->win.titleVisibility == NSWindowTitleVisible);
    CHECK([lw->win.appearance.name isEqualToString:NSAppearanceNameAqua]);
    CHECK(tureen_pal_window_close(lw) == TUREEN_OK);
    settle(0.2);
  }
  // maximized applies before the first show.
  tureen_window_desc zoom{};
  zoom.title = "zoom";
  zoom.width = 400;
  zoom.height = 300;
  zoom.url = "tureen://app/index.html";
  zoom.center = 1;
  zoom.maximized = 1;
  tureen_window *zw = nullptr;
  CHECK(tureen_pal_window_create(&zoom, &zw) == TUREEN_OK);
  if (zw) {
    CHECK(spin([&] { return zw->win.isVisible; }, 2));
    CHECK(zw->win.isZoomed);
    int maximized = 0;
    CHECK(tureen_pal_window_get_maximized(zw, &maximized) == TUREEN_OK);
    CHECK_EQ(maximized, 1);
    CHECK(tureen_pal_window_close(zw) == TUREEN_OK);
    settle(0.2);
  }
  // A hidden window opened maximized (state restore) is zoomed when shown.
  tureen_window_desc hidden_zoom = zoom;
  hidden_zoom.hidden = 1;
  tureen_window *hz = nullptr;
  CHECK(tureen_pal_window_create(&hidden_zoom, &hz) == TUREEN_OK);
  if (hz) {
    CHECK(!hz->win.isVisible);
    CHECK(tureen_pal_window_set_visible(hz, 1) == TUREEN_OK);
    CHECK(spin([&] { return hz->win.isVisible; }, 2));
    int maximized = 0;
    CHECK(tureen_pal_window_get_maximized(hz, &maximized) == TUREEN_OK);
    CHECK_EQ(maximized, 1);
    CHECK(tureen_pal_window_close(hz) == TUREEN_OK);
    settle(0.2);
  }
  [g_w->win makeKeyAndOrderFront:nil];
  settle(0.2);
}

// P5c: trafficLightPosition insets the three standard buttons and raises the
// title-bar container (tao's inset_traffic_lights), while the buttons keep
// their native y in the taller container, so their visible offset from the
// window top grows with y — the position Tauri shows. The inset is re-applied
// after a title change, a resize and after leaving native fullscreen, where
// AppKit resets the frames.
TEST(window_traffic_lights) {
  tureen_window_desc d{};
  d.title = "lights";
  d.width = 640;
  d.height = 480;
  d.url = "tureen://app/index.html";
  d.title_bar_style = TUREEN_TITLE_BAR_OVERLAY;
  d.hidden_title = 1;
  d.center = 1;

  // Native geometry from an identical window without the inset.
  tureen_window_desc native_desc = d;
  native_desc.title = "lights native";
  tureen_window *nw = nullptr;
  CHECK(tureen_pal_window_create(&native_desc, &nw) == TUREEN_OK);
  if (!nw) return;
  CHECK(spin([&] { return nw->win.isVisible; }, 2));
  NSButton *native_close = [nw->win standardWindowButton:NSWindowCloseButton];
  NSButton *native_mini = [nw->win standardWindowButton:NSWindowMiniaturizeButton];
  NSButton *native_zoom = [nw->win standardWindowButton:NSWindowZoomButton];
  CHECK(native_close != nil && native_mini != nil && native_zoom != nil);
  if (!native_close || !native_mini || !native_zoom) return;
  NSView *native_container = native_close.superview.superview;
  CHECK(native_container != nil);
  if (!native_container) return;
  NSArray<NSButton *> *native_buttons = @[ native_close, native_mini, native_zoom ];
  CGFloat native_top = NSHeight(nw->win.frame) - NSMaxY([native_close convertRect:native_close.bounds toView:nil]);
  CGFloat native_container_height = NSHeight(native_container.frame);
  CGFloat native_y = NSMinY(native_close.frame);
  CGFloat native_spacing = NSMinX(native_mini.frame) - NSMinX(native_close.frame);
  std::vector<NSRect> native_frames;
  for (NSButton *b in native_buttons) native_frames.push_back(b.frame);
  CHECK(tureen_pal_window_close(nw) == TUREEN_OK);
  settle(0.2);

  d.has_traffic_light_position = 1;
  d.traffic_light_x = 16;
  d.traffic_light_y = 28;
  tureen_window *w = nullptr;
  CHECK(tureen_pal_window_create(&d, &w) == TUREEN_OK);
  CHECK(w != nullptr);
  if (!w) return;
  CHECK(spin([&] { return w->win.isVisible; }, 2));
  NSButton *close = [w->win standardWindowButton:NSWindowCloseButton];
  NSButton *mini = [w->win standardWindowButton:NSWindowMiniaturizeButton];
  NSButton *zoom = [w->win standardWindowButton:NSWindowZoomButton];
  CHECK(close != nil && mini != nil && zoom != nil);
  if (!close || !mini || !zoom) return;
  NSView *container = close.superview.superview;
  CHECK(container != nil);
  if (!container) return;
  NSArray<NSButton *> *buttons = @[ close, mini, zoom ];
  CGFloat spacing = NSMinX(mini.frame) - NSMinX(close.frame);
  CHECK(std::fabs(spacing - native_spacing) < 0.5);
  CGFloat button_height = NSHeight(close.frame);
  CGFloat expected_height = button_height + 28;
  auto top_in_window = [&](NSView *v) {
    return NSHeight(w->win.frame) - NSMaxY([v convertRect:v.bounds toView:nil]);
  };
  auto inset = [&] {
    bool ok = std::fabs(NSMinX(close.frame) - 16) < 0.5 &&
              std::fabs((NSMinX(mini.frame) - NSMinX(close.frame)) - spacing) < 0.5 &&
              std::fabs(NSMinX(zoom.frame) - (16 + 2 * spacing)) < 0.5 &&
              std::fabs(NSHeight(container.frame) - expected_height) < 0.5 &&
              std::fabs(NSMaxY([container convertRect:container.bounds toView:nil]) - NSHeight(w->win.frame)) <
                  0.5;
    // Tauri keeps the native button y inside the taller container, so the
    // visible offset from the window top grows with the container. For a
    // 52 px titlebar this puts the lights at the vertical center, which is
    // the position the custom titlebar is designed around.
    CGFloat expected_top = native_top + expected_height - native_container_height;
    for (NSView *v in @[ close, mini, zoom ]) ok = ok && std::fabs(top_in_window(v) - expected_top) < 0.5;
    return ok;
  };
  auto reset = [&] {
    container.frame = NSMakeRect(NSMinX(container.frame), NSHeight(w->win.frame) - native_container_height,
                                 NSWidth(container.frame), native_container_height);
    for (NSUInteger i = 0; i < buttons.count; i++) buttons[i].frame = native_frames[i];
  };
  CHECK(inset());
  CHECK(std::fabs(NSMinY(close.frame) - native_y) < 0.5);
  id<NSWindowDelegate> delegate = (id<NSWindowDelegate>)w->delegate;
  // AppKit resets the buttons on a title change: the PAL re-applies the inset.
  reset();
  CHECK(std::fabs(NSMinX(close.frame) - NSMinX(native_frames[0])) < 0.5);
  CHECK(tureen_pal_window_set_title(w, "renamed") == TUREEN_OK);
  CHECK(inset());
  // AppKit can reset the frames on a resize too: windowDidResize: re-applies.
  reset();
  CHECK(tureen_pal_window_set_size(w, 720, 540) == TUREEN_OK);
  settle(0.2);
  CHECK(inset());
  // Leaving native fullscreen resets the frames too; the delegate re-applies.
  reset();
  CHECK([delegate respondsToSelector:@selector(windowDidExitFullScreen:)]);
  [delegate windowDidExitFullScreen:
                [NSNotification notificationWithName:NSWindowDidExitFullScreenNotification object:w->win]];
  CHECK(inset());
  CHECK(tureen_pal_window_close(w) == TUREEN_OK);
  settle(0.2);
  [g_w->win makeKeyAndOrderFront:nil];
  settle(0.2);
}

TEST(window_start_drag) {
  // The op is only valid during a mouse-down. Outside event dispatch AppKit
  // reports no current event, which the PAL must not turn into a fake drag.
  CHECK(tureen_pal_window_start_drag(nullptr) == TUREEN_INVALID_ARGUMENT);
  CHECK(tureen_pal_window_start_drag(g_w) == TUREEN_UNSUPPORTED);
  // WKWebView has no -webkit-app-region in this build if CSS.supports says
  // no; the page bridge then binds [data-tauri-drag-region] to the op.
  struct Probe {
    std::atomic<bool> done{false};
    std::atomic<bool> supported{false};
  };
  static Probe probe;
  probe.done.store(false);
  probe.supported.store(false);
  [g_w->view evaluateJavaScript:@"CSS.supports('-webkit-app-region','drag')"
              completionHandler:^(id result, NSError *error) {
                probe.supported.store([result boolValue]);
                probe.done.store(error == nil);
              }];
  CHECK(spin([&] { return probe.done.load(); }, 5));
  std::printf("  WKWebView -webkit-app-region support: %s\n", probe.supported.load() ? "yes" : "no");
}

// P5b: a drag on a zoomed window restores the normal size first, as a title
// bar drag does. The frame must not be clamped while the window server moves
// it (that ends the drag and snaps the window back to the zoomed frame);
// preventOverflow applies again when the gesture ends. The window stays
// hidden: moving a visible window far off screen is itself constrained by
// AppKit, so the notification is delivered directly.
TEST(window_drag_large_frame_no_snap) {
  // Regression: a window at least as large as the visible frame is legitimate
  // (the app asks for 1440x900 on a 1440x900 display). preventOverflow used to
  // force such a frame's origin back to the visible origin on every move,
  // which made a titlebar drag snap to a fixed position on mouse-up.
  NSRect visible = (NSScreen.mainScreen).visibleFrame;
  tureen_window_desc d{};
  d.title = "drag large";
  d.width = static_cast<int>(visible.size.width);
  d.height = static_cast<int>(visible.size.height);
  d.url = "tureen://app/index.html";
  d.title_bar_style = TUREEN_TITLE_BAR_OVERLAY;
  d.hidden_title = 1;
  d.hidden = 1;
  d.center = 1;
  d.prevent_overflow = 1;
  tureen_window *w = nullptr;
  CHECK(tureen_pal_window_create(&d, &w) == TUREEN_OK);
  CHECK(w != nullptr);
  if (!w) return;
  CHECK(!w->win.isVisible);
  CHECK(NSWidth(w->win.frame) >= NSWidth(visible) - 1);
  CHECK(NSHeight(w->win.frame) >= NSHeight(visible) - 1);
  NSPoint target = NSMakePoint(visible.origin.x + 40, visible.origin.y - 120);
  [w->win setFrameOrigin:target];
  CHECK(NSEqualPoints(w->win.frame.origin, target));
  id<NSWindowDelegate> delegate = (id<NSWindowDelegate>)w->delegate;
  [delegate windowDidMove:[NSNotification notificationWithName:NSWindowDidMoveNotification object:w->win]];
  CHECK(NSEqualPoints(w->win.frame.origin, target));
  tureen_cocoa_begin_window_drag(w);
  [delegate windowDidMove:[NSNotification notificationWithName:NSWindowDidMoveNotification object:w->win]];
  tureen_cocoa_end_window_drag(w);
  CHECK(NSEqualPoints(w->win.frame.origin, target));
  CHECK(tureen_pal_window_close(w) == TUREEN_OK);
  settle(0.2);
  [g_w->win makeKeyAndOrderFront:nil];
  settle(0.2);
}

TEST(window_drag_zoomed) {
  tureen_window_desc d{};
  d.title = "drag zoom";
  d.width = 480;
  d.height = 360;
  d.url = "tureen://app/index.html";
  d.title_bar_style = TUREEN_TITLE_BAR_OVERLAY;
  d.hidden_title = 1;
  d.hidden = 1;
  d.center = 1;
  d.prevent_overflow = 1;
  tureen_window *w = nullptr;
  CHECK(tureen_pal_window_create(&d, &w) == TUREEN_OK);
  CHECK(w != nullptr);
  if (!w) return;
  CHECK(!w->win.isVisible);
  CHECK(tureen_pal_window_set_maximized(w, 1) == TUREEN_OK);
  CHECK(spin([&] { return w->win.isZoomed; }, 2));
  NSRect zoomed = w->win.frame;
  // The unzoom before the window-server drag restores the normal frame. The
  // AppKit drag call returns immediately and may not deliver a mouseUp, so
  // the start hook arms the release watcher; the drag state must survive the
  // return.
  tureen_cocoa_start_window_drag(w, 1);
  CHECK(w->dragging);
  CHECK(w->drag_timer != nil);
  CHECK(!w->win.isZoomed);
  CHECK(NSHeight(w->win.frame) < NSHeight(zoomed) && NSWidth(w->win.frame) < NSWidth(zoomed));
  // windowDidMove: during the drag must not re-apply the zoomed frame.
  [w->win setFrameOrigin:NSMakePoint(-4000, -4000)];
  id<NSWindowDelegate> delegate = (id<NSWindowDelegate>)w->delegate;
  [delegate windowDidMove:[NSNotification notificationWithName:NSWindowDidMoveNotification object:w->win]];
  CHECK(NSMinX(w->win.frame) < -1000);
  // The end hook restores preventOverflow and stops the watcher.
  tureen_cocoa_end_window_drag(w);
  CHECK(!w->dragging);
  CHECK(w->drag_timer == nil);
  settle(0.2);
  NSRect visible = (w->win.screen ?: NSScreen.mainScreen).visibleFrame;
  auto titlebar_reachable = [&] {
    NSRect frame = w->win.frame;
    NSRect bar = NSMakeRect(frame.origin.x, NSMaxY(frame) - kTureenTitlebarStrip, frame.size.width,
                            kTureenTitlebarStrip);
    NSRect inter = NSIntersectionRect(bar, visible);
    return inter.size.width >= kTureenMinVisibleTitlebar - 1 && inter.size.height >= kTureenTitlebarStrip - 1;
  };
  CHECK(titlebar_reachable());
  // The watcher also ends the drag when the button is already released, as
  // in this test process.
  tureen_cocoa_start_window_drag(w, 1);
  CHECK(w->dragging);
  CHECK(w->drag_timer != nil);
  settle(0.2);
  CHECK(!w->dragging);
  CHECK(w->drag_timer == nil);
  CHECK(titlebar_reachable());
  CHECK(tureen_pal_window_close(w) == TUREEN_OK);
  settle(0.2);
  [g_w->win makeKeyAndOrderFront:nil];
  settle(0.2);
}

TEST(dev_origin_asset_subresource) {  // The dev server origin is http://127.0.0.1:<port>; check whether WebKit
  // lets that page load a tureen:// subresource.
  g_scheme_urls.clear();
  std::string page = "http://127.0.0.1:" + std::to_string(g_server->port) + "/page";
  tureen_window_desc d{};
  d.title = "dev origin";
  d.width = 320;
  d.height = 240;
  d.url = page.c_str();
  tureen_window *w = nullptr;
  CHECK(tureen_pal_window_create(&d, &w) == TUREEN_OK);
  bool got = spin(
      [] {
        for (const auto &u : g_scheme_urls)
          if (u.find("devprobe") != std::string::npos) return true;
        return false;
      },
      10);
  std::printf("  dev-origin tureen:// subresource: %s\n", got ? "requested" : "blocked");
  CHECK(got);
  // The media loader must reach the scheme handler too, and with Range: the
  // dev page is cross-origin to tureen://app, which is what decides whether
  // `tureen dev` needs a loopback fallback.
  bool media = spin(
      [] {
        for (const auto &r : g_scheme_ranges)
          if (r.first.find("mediaprobe") != std::string::npos) return true;
        return false;
      },
      10);
  std::string media_range = "<none>";
  for (const auto &r : g_scheme_ranges)
    if (r.first.find("mediaprobe") != std::string::npos && !r.second.empty()) media_range = r.second;
  std::printf("  dev-origin tureen:// media: %s (range %s)\n", media ? "requested" : "blocked", media_range.c_str());
  CHECK(media);
  if (w) tureen_pal_window_close(w);
  settle(0.3);
  [g_w->win makeKeyAndOrderFront:nil];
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
    cb.on_close_request = on_close_request;
    cb.on_quit_request = on_quit_request;
    cb.on_window_geometry = on_window_geometry;
    if (tureen_pal_init(&cb) != TUREEN_OK || tureen_pal_scheme_register("tureen") != TUREEN_OK) return 1;
    tureen_pal_module_callbacks mcb{};
    mcb.on_menu = [](void *, tureen_window *w, const char *id) { g_menu.emplace_back(w, id); };
    mcb.on_drop = [](void *, tureen_window *, const char *const *paths, size_t n) {
      g_drops.emplace_back(paths, paths + n);
    };
    mcb.on_drag_enter = [](void *, tureen_window *, const char *const *paths, size_t n, int has, int x, int y) {
      record_drag("enter", paths, n, has, x, y);
    };
    mcb.on_drag_over = [](void *, tureen_window *, const char *const *paths, size_t n, int has, int x, int y) {
      record_drag("over", paths, n, has, x, y);
    };
    mcb.on_drag_leave = [](void *, tureen_window *, const char *const *paths, size_t n, int has, int x, int y) {
      record_drag("leave", paths, n, has, x, y);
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
    // Shutdown is irreversible. Exercise both worker entry points last.
    std::atomic<bool> started{false}, stopped{false};
    bool rejected = false;
    std::thread poster([&] {
      started = true;
      for (int i = 0; i < 64 && !stopped; ++i) {
        tureen::pal::post_owned([] {});
        tureen_pal_post_main([](void *) {}, nullptr);
      }
      while (!stopped) std::this_thread::yield();
      rejected = !tureen::pal::post_owned([] {}) &&
                 tureen_pal_post_main([](void *) {}, nullptr) == TUREEN_ERROR;
    });
    while (!started) std::this_thread::yield();
    tureen_pal_quit(0);
    stopped = true;
    poster.join();
    if (!rejected) return 1;
    return rc;
  }
}
