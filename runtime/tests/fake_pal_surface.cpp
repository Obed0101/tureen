// Deterministic surface PAL for unit tests: records calls and accepts CPU
// frames without any real graphics stack. Lives in the fake PAL only.
#include <algorithm>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

#include "fake_pal.h"
#include "tureen/pal_surface.h"

struct tureen_surface {
  int width = 0, height = 0, format = 0, color_space = 0;
  double rect_x = 0, rect_y = 0, rect_w = 0, rect_h = 0, corner_radius = 0;
  int visible = 1, z = 0;
  int frame_submissions = 0;
  std::string last_frame;
};

namespace {
bool g_available = true;
std::string g_reason;
std::vector<tureen_surface *> g_surfaces;
int g_created = 0, g_destroyed = 0, g_submit_calls = 0, g_submit_rejected = 0;
}  // namespace

namespace fake {

void reset_surfaces() {
  for (auto *s : g_surfaces) delete s;
  g_surfaces.clear();
  g_available = true;
  g_reason.clear();
  g_created = g_destroyed = g_submit_calls = g_submit_rejected = 0;
}

void set_surface_available(bool available, std::string reason) {
  g_available = available;
  g_reason = std::move(reason);
}

int surfaces_created() { return g_created; }
int surfaces_destroyed() { return g_destroyed; }
int surface_submit_calls() { return g_submit_calls; }
int surface_submit_rejected() { return g_submit_rejected; }

std::vector<SurfaceView> surfaces() {
  std::vector<SurfaceView> out;
  for (const auto *s : g_surfaces) {
    SurfaceView v;
    v.width = s->width;
    v.height = s->height;
    v.format = s->format;
    v.color_space = s->color_space;
    v.rect_x = s->rect_x;
    v.rect_y = s->rect_y;
    v.rect_w = s->rect_w;
    v.rect_h = s->rect_h;
    v.corner_radius = s->corner_radius;
    v.visible = s->visible != 0;
    v.z = s->z;
    v.frames = s->frame_submissions;
    v.last_frame = s->last_frame;
    out.push_back(std::move(v));
  }
  return out;
}

}  // namespace fake

extern "C" {

tureen_status tureen_pal_surface_capabilities(tureen_window *w, tureen_surface_caps *out) {
  if (!w || !out) return TUREEN_INVALID_ARGUMENT;
  *out = {};
  out->available = g_available ? 1 : 0;
  out->reason = g_reason.empty() ? nullptr : g_reason.c_str();
  if (g_available) {
    out->backend = "fake";
    out->cpu_frames = 1;
    out->transparent = 1;
    out->max_surfaces = 8;
    out->max_width = 16384;
    out->max_height = 16384;
    out->corner_radius = 1;
  }
  return TUREEN_OK;
}

tureen_status tureen_pal_surface_create(tureen_window *w, const tureen_surface_desc *d, tureen_surface **out) {
  if (!w || !d || !out) return TUREEN_INVALID_ARGUMENT;
  if (!g_available) return TUREEN_UNSUPPORTED;
  if (d->width <= 0 || d->height <= 0) return TUREEN_INVALID_ARGUMENT;
  if (d->format != TUREEN_SURFACE_FORMAT_BGRA8 && d->format != TUREEN_SURFACE_FORMAT_RGBA8)
    return TUREEN_INVALID_ARGUMENT;
  if (d->color_space != TUREEN_SURFACE_COLOR_SPACE_SRGB) return TUREEN_INVALID_ARGUMENT;
  auto *s = new tureen_surface();
  s->width = d->width;
  s->height = d->height;
  s->format = d->format;
  s->color_space = d->color_space;
  s->rect_x = d->rect.x;
  s->rect_y = d->rect.y;
  s->rect_w = d->rect.width;
  s->rect_h = d->rect.height;
  s->corner_radius = d->corner_radius;
  s->visible = d->visible ? 1 : 0;
  s->z = d->z;
  g_surfaces.push_back(s);
  g_created++;
  *out = s;
  return TUREEN_OK;
}

tureen_status tureen_pal_surface_set_rect(tureen_surface *s, const tureen_surface_rect *r, double corner_radius) {
  if (!s || !r) return TUREEN_INVALID_ARGUMENT;
  s->rect_x = r->x;
  s->rect_y = r->y;
  s->rect_w = r->width;
  s->rect_h = r->height;
  s->corner_radius = corner_radius;
  return TUREEN_OK;
}

tureen_status tureen_pal_surface_set_visible(tureen_surface *s, int visible) {
  if (!s) return TUREEN_INVALID_ARGUMENT;
  s->visible = visible ? 1 : 0;
  return TUREEN_OK;
}

tureen_status tureen_pal_surface_set_z(tureen_surface *s, int z) {
  if (!s) return TUREEN_INVALID_ARGUMENT;
  s->z = z;
  return TUREEN_OK;
}

tureen_status tureen_pal_surface_submit_cpu(tureen_surface *s, const tureen_surface_frame_desc *f,
                                            const uint8_t *pixels, size_t len) {
  g_submit_calls++;
  if (!s || !f || !pixels) {
    g_submit_rejected++;
    return TUREEN_INVALID_ARGUMENT;
  }
  if (f->width != s->width || f->height != s->height) {
    g_submit_rejected++;
    return TUREEN_INVALID_ARGUMENT;
  }
  if (f->format != s->format || f->color_space != s->color_space) {
    g_submit_rejected++;
    return TUREEN_INVALID_ARGUMENT;
  }
  if (f->stride < f->width * 4) {
    g_submit_rejected++;
    return TUREEN_INVALID_ARGUMENT;
  }
  size_t needed = static_cast<size_t>(f->stride) * static_cast<size_t>(f->height);
  if (len != needed) {
    g_submit_rejected++;
    return TUREEN_INVALID_ARGUMENT;
  }
  s->frame_submissions++;
  s->last_frame.assign(reinterpret_cast<const char *>(pixels), len);
  return TUREEN_OK;
}

tureen_status tureen_pal_surface_destroy(tureen_surface *s) {
  if (!s) return TUREEN_INVALID_ARGUMENT;
  auto it = std::find(g_surfaces.begin(), g_surfaces.end(), s);
  if (it == g_surfaces.end()) return TUREEN_INVALID_ARGUMENT;
  g_surfaces.erase(it);
  delete s;
  g_destroyed++;
  return TUREEN_OK;
}

}  // extern "C"
