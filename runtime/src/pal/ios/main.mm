// No project code runs before the signed bundle's manifest configures the core.
#import <UIKit/UIKit.h>

#include "host.h"

void tureen_ios_attach(UIWindowScene *scene);
namespace {
__weak UIWindowScene *active_scene;
int app_argc;
char **app_argv;
}

UIWindowScene *tureen_ios_scene() { return active_scene; }

@interface TureenScene : UIResponder <UIWindowSceneDelegate>
@end

@implementation TureenScene
- (void)scene:(UIScene *)scene willConnectToSession:(UISceneSession *)session
              options:(UISceneConnectionOptions *)options {
  if (![scene isKindOfClass:UIWindowScene.class]) return;
  active_scene = (UIWindowScene *)scene;
  // A scene can disconnect without the process terminating. Reattach the
  // existing web view instead of reinitializing callbacks or the task pool.
  static tureen::Runtime runtime;
  if (!runtime.windows().empty()) {
    tureen_ios_attach(active_scene);
    return;
  }
  NSBundle *bundle = NSBundle.mainBundle;
  NSData *manifest = [NSData dataWithContentsOfURL:[bundle.bundleURL URLByAppendingPathComponent:@"tureen.json"]];
  if (!manifest.length) {
    NSLog(@"Tureen: missing bundle manifest");
    return;
  }
  NSURL *assets = [bundle.bundleURL URLByAppendingPathComponent:@"web" isDirectory:YES];
  auto lookup = [assets](std::string_view path) -> std::optional<tureen::AssetFile> {
    // Core passes a normalized absolute URL path, not a filesystem path.
    NSString *relative = [[NSString alloc] initWithBytes:path.data() + 1 length:path.size() - 1
                                                encoding:NSUTF8StringEncoding];
    // The core consumes the view synchronously. Retain this mapping until
    // the next lookup, independent of the surrounding autorelease pool.
    static NSData *mapped;
    mapped = [NSData dataWithContentsOfURL:[assets URLByAppendingPathComponent:relative]
                                   options:NSDataReadingMappedIfSafe error:nullptr];
    if (!mapped) return std::nullopt;
    return tureen::AssetFile{{mapped.length ? static_cast<const char *>(mapped.bytes) : "", mapped.length}, {}};
  };
  std::string_view config(static_cast<const char *>(manifest.bytes), manifest.length);
#if TUREEN_IOS_DEV
  NSString *origin = [bundle objectForInfoDictionaryKey:@"TureenDevOrigin"];
  bool started = tureen::ios::launch<true>(runtime, config, lookup, origin.UTF8String ?: "");
#else
  bool started = tureen::ios::launch<false>(runtime, config, lookup);
#endif
  if (!started) NSLog(@"Tureen: unsupported or invalid launch configuration");
}
- (void)sceneDidDisconnect:(UIScene *)scene {
  if (scene == active_scene) {
    tureen_ios_attach(nil);
    active_scene = nil;
  }
}
@end

@interface TureenApp : UIResponder <UIApplicationDelegate>
@end
@implementation TureenApp
- (UISceneConfiguration *)application:(UIApplication *)app configurationForConnectingSceneSession:(UISceneSession *)s
                               options:(UISceneConnectionOptions *)options {
  UISceneConfiguration *config = [[UISceneConfiguration alloc] initWithName:@"Tureen" sessionRole:s.role];
  config.delegateClass = TureenScene.class;
  return config;
}
@end

int tureen_ios_application_main() {
  return UIApplicationMain(app_argc, app_argv, nil, NSStringFromClass(TureenApp.class));
}

int main(int argc, char **argv) {
  @autoreleasepool {
    app_argc = argc;
    app_argv = argv;
    return tureen_pal_run();
  }
}
