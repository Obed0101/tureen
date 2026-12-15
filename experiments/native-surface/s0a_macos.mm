// S0a macOS spike: does public-API WKWebView transparency reveal a sibling
// CAMetalLayer under a transparent page, with DOM content still above it?
// Mode 0 uses public APIs only (the gate). Mode 1 is a private KVC control
// (drawsBackground) kept only to prove the rendering/capture setup works; it
// is rejected for Tureen (ADR 0017 public-APIs-only decision).
#import <Cocoa/Cocoa.h>
#import <WebKit/WebKit.h>
#import <Metal/Metal.h>
#import <QuartzCore/QuartzCore.h>
#include <cstdio>
#include <cstdlib>
#include <dlfcn.h>

typedef CGImageRef (*CgWindowImg)(CGRect, CGWindowListOption, CGWindowID, CGWindowImageOption);

static void dump_center(CGImageRef img, const char *label) {
  if (!img) {
    std::printf("%s: no image\n", label);
    return;
  }
  size_t iw = CGImageGetWidth(img), ih = CGImageGetHeight(img);
  std::printf("%s: %zux%zu\n", label, iw, ih);
  CFDataRef data = CGDataProviderCopyData(CGImageGetDataProvider(img));
  const unsigned char *px = CFDataGetBytePtr(data);
  size_t bpr = CGImageGetBytesPerRow(img), bpp = CGImageGetBitsPerPixel(img) / 8;
  int pts[5][2] = {{50, 50}, {100, 150}, {static_cast<int>(iw / 2), static_cast<int>(ih / 2)},
                   {static_cast<int>(iw * 3 / 4), static_cast<int>(ih / 3)},
                   {static_cast<int>(iw - 50), static_cast<int>(ih - 50)}};
  const char *names[5] = {"topleft", "leftmid", "center", "rightmid", "bottomright"};
  for (int i = 0; i < 5; i++) {
    size_t x = pts[i][0], y = pts[i][1];
    if (x >= iw) x = iw - 1;
    if (y >= ih) y = ih - 1;
    const unsigned char *p = px + y * bpr + x * bpp;
    std::printf("  %s (%zu,%zu): %u %u %u %u\n", names[i], x, y, static_cast<unsigned>(p[0]),
                static_cast<unsigned>(p[1]), static_cast<unsigned>(p[2]), bpp > 3 ? static_cast<unsigned>(p[3]) : 255);
  }
  CFRelease(data);
}

@interface SpikeDelegate : NSObject <NSApplicationDelegate, WKNavigationDelegate>
@property(strong) NSWindow *win;
@property(strong) WKWebView *web;
@property(strong) NSView *under;
@property(strong) id<MTLDevice> dev;
@property(strong) id<MTLCommandQueue> queue;
@property(assign) int mode;
@end

@implementation SpikeDelegate
- (void)applicationDidFinishLaunching:(NSNotification *)n {
  (void)n;
  self.win = [[NSWindow alloc] initWithContentRect:NSMakeRect(100, 100, 400, 300)
                                         styleMask:NSWindowStyleMaskTitled | NSWindowStyleMaskClosable |
                                                   NSWindowStyleMaskResizable
                                           backing:NSBackingStoreBuffered
                                             defer:NO];
  self.win.title = @"S0a";
  NSView *content = self.win.contentView;

  self.under = [[NSView alloc] initWithFrame:content.bounds];
  self.under.wantsLayer = YES;
  self.under.autoresizingMask = NSViewWidthSizable | NSViewHeightSizable;
  CAMetalLayer *layer = [CAMetalLayer layer];
  self.dev = MTLCreateSystemDefaultDevice();
  std::printf("device=%s\n", self.dev ? [[self.dev name] UTF8String] : "none");
  if (self.dev) {
    layer.device = self.dev;
    layer.pixelFormat = MTLPixelFormatBGRA8Unorm;
    layer.framebufferOnly = NO;
    layer.drawableSize = CGSizeMake(400 * 2, 300 * 2);
    self.queue = [self.dev newCommandQueue];
  }
  layer.backgroundColor = CGColorCreateSRGB(0.0, 1.0, 0.0, 1.0);
  self.under.layer = layer;
  [content addSubview:self.under];

  WKWebViewConfiguration *cfg = [WKWebViewConfiguration new];
  self.web = [[WKWebView alloc] initWithFrame:content.bounds configuration:cfg];
  self.web.autoresizingMask = NSViewWidthSizable | NSViewHeightSizable;
  self.web.navigationDelegate = self;
  if (@available(macOS 12.0, *)) {
    self.web.underPageBackgroundColor = NSColor.clearColor;
  }
  if (self.mode == 2) {  // public layer knobs only
    self.web.wantsLayer = YES;
    self.web.layer.backgroundColor = NSColor.clearColor.CGColor;
    self.web.layer.opaque = NO;
  }
  if (self.mode == 3) {  // transparent window + layer knobs
    self.win.opaque = NO;
    self.win.backgroundColor = NSColor.clearColor;
    self.web.wantsLayer = YES;
  }
  if (self.mode == 1) {  // DIAGNOSTIC ONLY: not a Tureen-compatible API
    [self.web setValue:@NO forKey:@"drawsBackground"];
  }
  [content addSubview:self.web positioned:NSWindowAbove relativeTo:self.under];
  [self.win makeKeyAndOrderFront:nil];
  [NSApp activateIgnoringOtherApps:YES];
  NSString *html =
      @"<!doctype html><html><head><style>"
      @"html,body{margin:0;width:100%;height:100%;background:transparent;overflow:hidden}"
      @".panel{position:absolute;left:200px;top:50px;width:150px;height:150px;background:rgb(0,0,255)}"
      @"</style></head><body><div class='panel'></div></body></html>";
  [self.web loadHTMLString:html baseURL:nil];
  [NSTimer scheduledTimerWithTimeInterval:2.0 target:self selector:@selector(capture) userInfo:nil repeats:NO];
}

- (void)webView:(WKWebView *)webView didFinishNavigation:(WKNavigation *)navigation {
  (void)webView;
  (void)navigation;
  std::printf("navigation finished\n");
}

- (void)capture {
  if (self.dev) {
    id<CAMetalDrawable> drawable = [(CAMetalLayer *)self.under.layer nextDrawable];
    if (drawable) {
      MTLRenderPassDescriptor *rp = [MTLRenderPassDescriptor renderPassDescriptor];
      rp.colorAttachments[0].texture = drawable.texture;
      rp.colorAttachments[0].loadAction = MTLLoadActionClear;
      rp.colorAttachments[0].storeAction = MTLStoreActionStore;
      rp.colorAttachments[0].clearColor = MTLClearColorMake(0, 1, 0, 1);
      id<MTLCommandBuffer> cb = [self.queue commandBuffer];
      id<MTLRenderCommandEncoder> enc = [cb renderCommandEncoderWithDescriptor:rp];
      [enc endEncoding];
      [cb presentDrawable:drawable];
      [cb commit];
    } else {
      std::printf("no drawable\n");
    }
  }
  dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (int64_t)(0.5 * NSEC_PER_SEC)), dispatch_get_main_queue(), ^{
    std::printf("mode=%d screenCaptureAccess=%d\n", self.mode, CGPreflightScreenCaptureAccess());
    CgWindowImg fn = (CgWindowImg)dlsym(RTLD_DEFAULT, "CGWindowListCreateImage");
    CGImageRef img = fn ? fn(CGRectNull, kCGWindowListOptionIncludingWindow, (CGWindowID)self.win.windowNumber,
                             kCGWindowImageBoundsIgnoreFraming)
                        : nullptr;
    dump_center(img, "window");
    if (img) CFRelease(img);
    [self.web evaluateJavaScript:@"JSON.stringify({bg:getComputedStyle(document.body).backgroundColor})"
               completionHandler:^(id r, NSError *e) {
                 (void)e;
                 std::printf("js: %s\n", r ? [[r description] UTF8String] : "nil");
                 [NSApp terminate:nil];
               }];
  });
}
@end

int main(int argc, char **argv) {
  @autoreleasepool {
    SpikeDelegate *d = [SpikeDelegate new];
    d.mode = argc > 1 ? atoi(argv[1]) : 0;
    NSApplication *app = [NSApplication sharedApplication];
    [app setActivationPolicy:NSApplicationActivationPolicyRegular];
    app.delegate = d;
    [app run];
  }
  return 0;
}
