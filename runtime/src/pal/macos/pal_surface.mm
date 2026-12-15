// macOS native surfaces (ADR 0017). S0a verified that WKWebView on macOS 27
// draws an opaque white backing over a sibling CAMetalLayer when only public
// APIs are used (underPageBackgroundColor, layer properties and CSS
// transparency). Per the settled public-API-only decision macOS reports
// unavailable and creates no surface; the private drawsBackground KVC is not
// used. A later public-API path needs a separate ADR and spike.
#include "tureen/pal_surface.h"

extern "C" {

tureen_status tureen_pal_surface_capabilities(tureen_window *, tureen_surface_caps *out) {
  if (!out) return TUREEN_INVALID_ARGUMENT;
  *out = {};
  out->available = 0;
  out->reason = "public-api-transparency-unavailable";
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
