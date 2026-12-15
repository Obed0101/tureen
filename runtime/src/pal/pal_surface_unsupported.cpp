// Native surfaces for platforms without an accepted backend yet (ADR 0017).
// Linux waits on the S0b WebKitGTK transparency/compositor spike, Windows on
// the S0c WebView2 hosting spike, and mobile is out of scope for v1. Report
// available = 0 with an honest reason instead of pretending to present.
#include "tureen/pal_surface.h"

#if defined(__APPLE__)
#include <TargetConditionals.h>
#endif

namespace {
#if defined(__ANDROID__) || (defined(__APPLE__) && defined(TARGET_OS_IPHONE) && TARGET_OS_IPHONE)
constexpr const char *kReason = "mobile-unsupported";
#elif defined(_WIN32)
constexpr const char *kReason = "windows-hosting-spike-pending";
#elif defined(__linux__)
constexpr const char *kReason = "linux-compositor-spike-pending";
#else
constexpr const char *kReason = "backend-not-implemented";
#endif
}  // namespace

extern "C" {

tureen_status tureen_pal_surface_capabilities(tureen_window *, tureen_surface_caps *out) {
  if (!out) return TUREEN_INVALID_ARGUMENT;
  *out = {};
  out->available = 0;
  out->reason = kReason;
  return TUREEN_OK;
}

tureen_status tureen_pal_surface_create(tureen_window *, const tureen_surface_desc *, tureen_surface **) {
  return TUREEN_UNSUPPORTED;
}

tureen_status tureen_pal_surface_set_rect(tureen_surface *, const tureen_surface_rect *, double) {
  return TUREEN_UNSUPPORTED;
}

tureen_status tureen_pal_surface_set_visible(tureen_surface *, int) { return TUREEN_UNSUPPORTED; }

tureen_status tureen_pal_surface_set_z(tureen_surface *, int) { return TUREEN_UNSUPPORTED; }

tureen_status tureen_pal_surface_submit_cpu(tureen_surface *, const tureen_surface_frame_desc *, const uint8_t *,
                                            size_t) {
  return TUREEN_UNSUPPORTED;
}

tureen_status tureen_pal_surface_destroy(tureen_surface *) { return TUREEN_UNSUPPORTED; }

}  // extern "C"
