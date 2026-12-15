/* Tureen platform abstraction layer: native surfaces (ADR 0017).
 *
 * One optional built-in module presents runtime-owned native layers below a
 * window's single WebView document layer. Same rules as pal.h: main thread
 * only, and every function a platform cannot provide returns
 * TUREEN_UNSUPPORTED (or reports available = 0 with a stable reason from
 * tureen_pal_surface_capabilities). Nothing silently succeeds.
 *
 * The page never calls these functions directly. Page JavaScript controls
 * only rectangles, visibility, z-order and lifecycle through surface.*
 * operations; trusted in-process producers supply frames through the core
 * surface sink, never through JSON or the custom-scheme byte channel.
 */
#ifndef TUREEN_PAL_SURFACE_H
#define TUREEN_PAL_SURFACE_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#include "status.h"

typedef struct tureen_window tureen_window;
typedef struct tureen_surface tureen_surface; /* one native layer owned by the PAL */

typedef enum tureen_surface_format {
  TUREEN_SURFACE_FORMAT_BGRA8 = 1, /* premultiplied alpha */
  TUREEN_SURFACE_FORMAT_RGBA8 = 2  /* premultiplied alpha */
} tureen_surface_format;

typedef enum tureen_surface_color_space {
  TUREEN_SURFACE_COLOR_SPACE_SRGB = 1
} tureen_surface_color_space;

typedef struct tureen_surface_rect {
  double x, y;      /* logical CSS pixels from the WebView viewport top-left */
  double width, height;
} tureen_surface_rect;

typedef struct tureen_surface_caps {
  int available;           /* nonzero only when a verified transparent backend can present */
  const char *reason;      /* static string when available is 0; may be NULL otherwise */
  const char *backend;     /* static name such as "metal", "fake"; NULL when none */
  int gpu;                 /* nonzero: hardware-accelerated presentation */
  int cpu_frames;          /* nonzero: PAL accepts CPU frames */
  int gpu_import;          /* reserved for a future handle transport; 0 in v1 */
  int transparent;         /* nonzero: transparent WebView over the surface is supported */
  int max_surfaces;        /* per window; 0: use the core default */
  int max_width, max_height;
  int corner_radius;       /* nonzero: uniform rounded clipping is supported */
} tureen_surface_caps;

typedef struct tureen_surface_desc {
  int width, height;       /* frame pixels */
  int format;              /* tureen_surface_format */
  int color_space;         /* tureen_surface_color_space */
  tureen_surface_rect rect; /* already clipped by the core */
  double corner_radius;    /* logical pixels, already clamped by the core */
  int visible;
  int z;
} tureen_surface_desc;

typedef struct tureen_surface_frame_desc {
  int width, height;       /* must match the surface descriptor */
  int stride;              /* bytes per row, at least width * 4 */
  int format;              /* matches the surface format */
  int color_space;         /* matches the surface color space */
  uint64_t sequence;       /* monotonically increasing per producer */
  uint64_t timestamp_ns;   /* presentation time hint; 0 = now */
} tureen_surface_frame_desc;

/* Fills `out`. Returns TUREEN_OK with available = 0 and a static reason when
 * the platform has no supported backend, TUREEN_UNSUPPORTED when the platform
 * cannot answer at all. Never reports available = 1 without public-API
 * WebView transparency over the surface layer (ADR 0017). */
tureen_status tureen_pal_surface_capabilities(tureen_window *w, tureen_surface_caps *out);

/* Creates the native layer below the window's WebView. On failure nothing
 * remains attached. `d` is validated by the core and again by the PAL. */
tureen_status tureen_pal_surface_create(tureen_window *w, const tureen_surface_desc *d, tureen_surface **out);

/* Updates logical geometry and rounded-corner clipping. Partial off-screen
 * rectangles are clipped by the PAL; they are not errors. */
tureen_status tureen_pal_surface_set_rect(tureen_surface *s, const tureen_surface_rect *r, double corner_radius);
tureen_status tureen_pal_surface_set_visible(tureen_surface *s, int visible);
tureen_status tureen_pal_surface_set_z(tureen_surface *s, int z);

/* Presents one CPU frame. `pixels` is valid only during the call: the PAL
 * copies or uploads it before returning. First slice: main thread only;
 * threaded/async producer uploads belong to the producer integration phase.
 * Returns TUREEN_UNSUPPORTED if the PAL cannot upload CPU frames and
 * TUREEN_INVALID_ARGUMENT for a descriptor that fails PAL validation. */
tureen_status tureen_pal_surface_submit_cpu(tureen_surface *s, const tureen_surface_frame_desc *f,
                                            const uint8_t *pixels, size_t len);

/* Detaches the layer and releases all native resources. After this returns
 * `s` is invalid. Also called by the core on navigation, window close and
 * quit before the PAL window is destroyed. */
tureen_status tureen_pal_surface_destroy(tureen_surface *s);

#ifdef __cplusplus
}
#endif

#endif /* TUREEN_PAL_SURFACE_H */
