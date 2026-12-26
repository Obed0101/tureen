// Linux PAL: memory and rendering policy for WebKitGTK.
//  - Without a usable GPU render node, Mesa can only emulate OpenGL on the
//    CPU (llvmpipe). WebKit's accelerated compositing then costs memory and
//    time for no gain, so it is turned off and, on X11, the DMA-BUF renderer
//    too. Machines with a render node keep WebKit's defaults.
//  - Once a page has loaded, free heap pages that start-up left unused.
// See specs/core/ARCHITECTURE.md#process-model.
#include <dirent.h>
#include <unistd.h>

#include <cstdlib>
#include <cstring>
#include <iterator>
#include <string>
#include <string_view>

#if defined(__GLIBC__)
#include <malloc.h>
#endif

#include "pal_gtk_internal.h"

namespace {

bool g_software_only = false;
bool g_trim_pending = false;

// Mesa (and WebKit's DMA-BUF renderer) need a DRM render node the user can
// open; without one every GL context is a software rasterizer.
bool usable_render_node() {
  DIR *dir = opendir("/dev/dri");
  if (!dir) return false;
  bool found = false;
  while (dirent *e = readdir(dir)) {
    const std::string_view name(std::data(e->d_name));
    if (name.substr(0, 7) != "renderD") continue;
    std::string path = "/dev/dri/";
    path.append(name);
    if (access(path.c_str(), R_OK | W_OK) == 0) {
      found = true;
      break;
    }
  }
  closedir(dir);
  return found;
}

// GDK 3 picks Wayland when a compositor is reachable. Only an explicit X11
// choice, or no sign of Wayland at all, counts as X11 here.
bool x11_session() {
  const char *backend = std::getenv("GDK_BACKEND");
  if (backend && *backend && std::strcmp(backend, "*") != 0) return std::string_view(backend).substr(0, 3) == "x11";
  const char *wayland = std::getenv("WAYLAND_DISPLAY");
  const char *session = std::getenv("XDG_SESSION_TYPE");
  const char *display = std::getenv("DISPLAY");
  return !(wayland && *wayland) && !(session && std::strcmp(session, "wayland") == 0) && display && *display;
}

// Runs before main, while the process has one thread: setenv is not safe
// once other threads (GDBus, single-instance checks) may read the
// environment. WEBKIT_DISABLE_DMABUF_RENDERER is WebKit's own switch; a
// value the user set is kept.
__attribute__((constructor)) void rendering_policy() {
  g_software_only = !usable_render_node();
  if (g_software_only && x11_session()) setenv("WEBKIT_DISABLE_DMABUF_RENDERER", "1", 0);
}

}  // namespace

void tureen_gtk_configure_view(WebKitSettings *s) {
  if (g_software_only)
    webkit_settings_set_hardware_acceleration_policy(s, WEBKIT_HARDWARE_ACCELERATION_POLICY_NEVER);
}

void tureen_gtk_page_loaded() {
#if defined(__GLIBC__)
  if (g_trim_pending) return;
  g_trim_pending = true;
  // One second later, when the page's own start-up work has settled.
  g_timeout_add_seconds(1, [](gpointer) -> gboolean {
    g_trim_pending = false;
    malloc_trim(0);
    return G_SOURCE_REMOVE;
  }, nullptr);
#endif
}
