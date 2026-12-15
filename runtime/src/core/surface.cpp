// Runtime-owned native surface state and frame sink validation (ADR 0017).
#include "surface.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>

namespace tureen {

namespace {

json::Value json_double(double v) {
  if (v == 0) v = 0;  // normalize -0
  char buf[64];
  std::snprintf(buf, sizeof buf, "%.15g", v);
  return json::Value::number_token(buf);
}

json::Value error_details(const std::string &reason) {
  json::Value d = json::Value::object();
  d.set("reason", json::Value::string(reason));
  return d;
}

}  // namespace

bool surface_number(const json::Value &v, double *out) {
  if (!out || !v.is_number()) return false;
  const std::string &t = v.text();
  if (t.empty() || t.size() > 64) return false;
  char *end = nullptr;
  double d = std::strtod(t.c_str(), &end);
  if (!end || *end != '\0' || !std::isfinite(d)) return false;
  *out = d;
  return true;
}

bool SurfaceManager::valid_id(const std::string &id) {
  if (id.empty() || id.size() > 64) return false;
  for (unsigned char c : id)
    if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '-')) return false;
  return true;
}

SurfaceManager::SurfaceManager(Runtime &rt) : rt_(rt) {}

SurfaceManager::~SurfaceManager() {
  for (auto &kv : surfaces_)
    for (auto &r : kv.second)
      if (r && r->native) {
        tureen_pal_surface_destroy(r->native);
        r->native = nullptr;
      }
  surfaces_.clear();
}

Result SurfaceManager::error_from_status(tureen_status s, const char *what) {
  if (s == TUREEN_UNSUPPORTED) return Result::error(code::kUnsupported, std::string(what) + " is not supported");
  if (s == TUREEN_INVALID_ARGUMENT) return Result::error(code::kInvalidArgument, std::string(what) + ": rejected");
  return Result::error(code::kInternal, std::string(what) + " failed");
}

SurfaceCapabilities SurfaceManager::capabilities(uint64_t window_id) const {
  SurfaceCapabilities out;
  tureen_window *w = rt_.native_window(window_id);
  if (!w) {
    out.reason = "no-window";
    return out;
  }
  tureen_surface_caps caps{};
  tureen_status st = tureen_pal_surface_capabilities(w, &caps);
  if (st != TUREEN_OK) {
    out.available = false;
    out.reason = "unsupported-platform";
    return out;
  }
  out.available = caps.available != 0;
  if (caps.reason && *caps.reason) out.reason = caps.reason;
  if (caps.backend && *caps.backend) {
    SurfaceBackend b;
    b.name = caps.backend;
    b.gpu = caps.gpu != 0;
    b.cpu_frames = caps.cpu_frames != 0;
    b.gpu_import = caps.gpu_import != 0;
    b.transparent = caps.transparent != 0;
    out.backends.push_back(std::move(b));
  }
  if (caps.max_surfaces > 0) out.max_surfaces = std::min(caps.max_surfaces, kMaxSurfaces);
  if (caps.max_width > 0) out.max_width = std::min(caps.max_width, kMaxDimension);
  if (caps.max_height > 0) out.max_height = std::min(caps.max_height, kMaxDimension);
  if (caps.available && caps.corner_radius == 0) out.corner_radius = false;
  if (!out.available && out.reason.empty()) out.reason = "unsupported-platform";
  return out;
}

SurfaceManager::Record *SurfaceManager::find(uint64_t window_id, const std::string &id) {
  auto it = surfaces_.find(window_id);
  if (it == surfaces_.end()) return nullptr;
  for (auto &r : it->second)
    if (r && r->id == id) return r.get();
  return nullptr;
}

const SurfaceManager::Record *SurfaceManager::find(uint64_t window_id, const std::string &id) const {
  auto it = surfaces_.find(window_id);
  if (it == surfaces_.end()) return nullptr;
  for (const auto &r : it->second)
    if (r && r->id == id) return r.get();
  return nullptr;
}

void SurfaceManager::compute_geometry(Record &r) const {
  int win_w = 0, win_h = 0;
  if (auto info = rt_.window_info(r.window_id)) {
    win_w = info->width;
    win_h = info->height;
  }
  const SurfaceRect &req = r.requested_rect;
  double x1 = std::max(0.0, req.x);
  double y1 = std::max(0.0, req.y);
  double x2 = std::min(static_cast<double>(win_w), req.x + req.width);
  double y2 = std::min(static_cast<double>(win_h), req.y + req.height);
  r.rect.x = x1;
  r.rect.y = y1;
  r.rect.width = std::max(0.0, x2 - x1);
  r.rect.height = std::max(0.0, y2 - y1);
  double max_r = std::min(r.rect.width, r.rect.height) / 2.0;
  r.corner_radius = std::max(0.0, std::min(r.requested_corner_radius, max_r));
}

bool SurfaceManager::apply_geometry(Record &r) {
  if (!r.native) return true;
  tureen_surface_rect rect{r.rect.x, r.rect.y, r.rect.width, r.rect.height};
  return tureen_pal_surface_set_rect(r.native, &rect, r.corner_radius) == TUREEN_OK;
}

SurfaceInfo SurfaceManager::info_of(const Record &r) {
  SurfaceInfo i;
  i.id = r.id;
  i.rect = r.rect;
  i.corner_radius = r.corner_radius;
  i.width = r.width;
  i.height = r.height;
  i.format = r.format;
  i.color_space = r.color_space;
  i.visible = r.visible;
  i.z = r.z;
  i.has_frame = r.has_frame;
  i.lost = r.lost;
  i.frames_submitted = r.frames_submitted;
  return i;
}

std::vector<SurfaceInfo> SurfaceManager::list(uint64_t window_id) const {
  std::vector<SurfaceInfo> out;
  auto it = surfaces_.find(window_id);
  if (it == surfaces_.end()) return out;
  out.reserve(it->second.size());
  for (const auto &r : it->second)
    if (r) out.push_back(info_of(*r));
  return out;
}

json::Value SurfaceManager::info_json(const SurfaceInfo &info) {
  json::Value rect = json::Value::object();
  rect.set("x", json_double(info.rect.x));
  rect.set("y", json_double(info.rect.y));
  rect.set("width", json_double(info.rect.width));
  rect.set("height", json_double(info.rect.height));
  json::Value o = json::Value::object();
  o.set("id", json::Value::string(info.id));
  o.set("rect", std::move(rect));
  o.set("cornerRadius", json_double(info.corner_radius));
  o.set("pixelWidth", json::Value::number(info.width));
  o.set("pixelHeight", json::Value::number(info.height));
  o.set("visible", json::Value::boolean(info.visible));
  o.set("z", json::Value::number(info.z));
  o.set("hasFrame", json::Value::boolean(info.has_frame));
  return o;
}

json::Value SurfaceManager::metadata(uint64_t window_id) const {
  json::Value a = json::Value::array();
  for (const auto &i : list(window_id)) a.push(info_json(i));
  return a;
}

Result SurfaceManager::create(uint64_t window_id, const SurfaceCreateRequest &req) {
  if (!rt_.native_window(window_id) || !rt_.window_info(window_id))
    return Result::error(code::kNotFound, "no such window");
  SurfaceCapabilities caps = capabilities(window_id);
  if (!caps.available) {
    std::string msg = "surface presentation is unavailable";
    if (!caps.reason.empty()) msg += ": " + caps.reason;
    return Result::error(code::kUnsupported, msg, error_details(caps.reason));
  }
  if (!valid_id(req.id))
    return Result::error(code::kInvalidArgument, "surface.create: id must be 1-64 characters of [a-z0-9_-]");
  if (req.width <= 0 || req.height <= 0)
    return Result::error(code::kInvalidArgument, "surface.create: width and height must be positive");
  if (req.width > caps.max_width || req.height > caps.max_height)
    return Result::error(code::kLimit, "surface.create: dimensions exceed the backend limit");
  if (static_cast<uint64_t>(req.width) * static_cast<uint64_t>(req.height) > kMaxPixels)
    return Result::error(code::kLimit, "surface.create: total pixel area exceeds the limit");
  if (req.format != TUREEN_SURFACE_FORMAT_BGRA8 && req.format != TUREEN_SURFACE_FORMAT_RGBA8)
    return Result::error(code::kInvalidArgument, "surface.create: unknown pixel format");
  if (req.color_space != TUREEN_SURFACE_COLOR_SPACE_SRGB)
    return Result::error(code::kInvalidArgument, "surface.create: unsupported color space");
  if (!std::isfinite(req.rect.x) || !std::isfinite(req.rect.y) || !std::isfinite(req.rect.width) ||
      !std::isfinite(req.rect.height) || req.rect.width <= 0 || req.rect.height <= 0 ||
      req.rect.width > 1000000 || req.rect.height > 1000000)
    return Result::error(code::kInvalidArgument, "surface.create: rect must have finite positive width and height");
  if (!std::isfinite(req.corner_radius) || req.corner_radius < 0)
    return Result::error(code::kInvalidArgument, "surface.create: cornerRadius must be a finite non-negative number");
  if (req.z < -kMaxZ || req.z > kMaxZ)
    return Result::error(code::kInvalidArgument, "surface.create: z is out of range");
  auto it = surfaces_.find(window_id);
  size_t count = it == surfaces_.end() ? 0 : it->second.size();
  if (count >= static_cast<size_t>(caps.max_surfaces))
    return Result::error(code::kLimit, "surface.create: too many surfaces in this window");
  if (find(window_id, req.id))
    return Result::error(code::kAlreadyExists, "surface.create: a surface with this id already exists");

  auto rec = std::make_unique<Record>();
  rec->id = req.id;
  rec->window_id = window_id;
  rec->width = req.width;
  rec->height = req.height;
  rec->format = req.format;
  rec->color_space = req.color_space;
  rec->requested_rect = req.rect;
  rec->requested_corner_radius = req.corner_radius;
  rec->visible = req.visible;
  rec->z = req.z;
  rec->order = next_order_++;
  compute_geometry(*rec);

  tureen_surface_desc desc{};
  desc.width = rec->width;
  desc.height = rec->height;
  desc.format = rec->format;
  desc.color_space = rec->color_space;
  desc.rect = {rec->rect.x, rec->rect.y, rec->rect.width, rec->rect.height};
  desc.corner_radius = rec->corner_radius;
  desc.visible = rec->visible ? 1 : 0;
  desc.z = rec->z;
  tureen_surface *native = nullptr;
  tureen_status st = tureen_pal_surface_create(rt_.native_window(window_id), &desc, &native);
  if (st != TUREEN_OK || !native) {
    if (st == TUREEN_OK) st = TUREEN_ERROR;
    return error_from_status(st, "surface.create");
  }
  rec->native = native;
  surfaces_[window_id].push_back(std::move(rec));
  json::Value out = json::Value::object();
  out.set("id", json::Value::string(req.id));
  return Result::ok(std::move(out));
}

Result SurfaceManager::set_rect(uint64_t window_id, const std::string &id, const SurfaceRect &rect,
                                const std::optional<double> &corner_radius) {
  Record *r = find(window_id, id);
  if (!r) return Result::error(code::kNotFound, "surface.setRect: no such surface");
  if (!std::isfinite(rect.x) || !std::isfinite(rect.y) || !std::isfinite(rect.width) ||
      !std::isfinite(rect.height) || rect.width <= 0 || rect.height <= 0 || rect.width > 1000000 ||
      rect.height > 1000000)
    return Result::error(code::kInvalidArgument, "surface.setRect: rect must have finite positive width and height");
  if (corner_radius && (!std::isfinite(*corner_radius) || *corner_radius < 0))
    return Result::error(code::kInvalidArgument,
                         "surface.setRect: cornerRadius must be a finite non-negative number");
  Record next = *r;  // Record holds plain fields; native is not copied by value ownership, we only copy state
  next.native = nullptr;
  next.requested_rect = rect;
  if (corner_radius) next.requested_corner_radius = *corner_radius;
  compute_geometry(next);
  if (r->native) {
    tureen_surface_rect pr{next.rect.x, next.rect.y, next.rect.width, next.rect.height};
    tureen_status st = tureen_pal_surface_set_rect(r->native, &pr, next.corner_radius);
    if (st != TUREEN_OK) return error_from_status(st, "surface.setRect");
  }
  r->requested_rect = next.requested_rect;
  r->requested_corner_radius = next.requested_corner_radius;
  r->rect = next.rect;
  r->corner_radius = next.corner_radius;
  return Result::ok();
}

Result SurfaceManager::set_visible(uint64_t window_id, const std::string &id, bool visible) {
  Record *r = find(window_id, id);
  if (!r) return Result::error(code::kNotFound, "surface.setVisible: no such surface");
  if (r->native) {
    tureen_status st = tureen_pal_surface_set_visible(r->native, visible ? 1 : 0);
    if (st != TUREEN_OK) return error_from_status(st, "surface.setVisible");
  }
  r->visible = visible;
  return Result::ok();
}

Result SurfaceManager::set_z(uint64_t window_id, const std::string &id, int z) {
  Record *r = find(window_id, id);
  if (!r) return Result::error(code::kNotFound, "surface.setZOrder: no such surface");
  if (z < -kMaxZ || z > kMaxZ)
    return Result::error(code::kInvalidArgument, "surface.setZOrder: z is out of range");
  if (r->native) {
    tureen_status st = tureen_pal_surface_set_z(r->native, z);
    if (st != TUREEN_OK) return error_from_status(st, "surface.setZOrder");
  }
  r->z = z;
  return Result::ok();
}

Result SurfaceManager::destroy(uint64_t window_id, const std::string &id) {
  auto it = surfaces_.find(window_id);
  if (it == surfaces_.end()) return Result::error(code::kNotFound, "surface.destroy: no such surface");
  auto &vec = it->second;
  for (auto vit = vec.begin(); vit != vec.end(); ++vit) {
    if (!*vit || (*vit)->id != id) continue;
    tureen_surface *native = (*vit)->native;
    (*vit)->native = nullptr;
    if (native) {
      tureen_status st = tureen_pal_surface_destroy(native);
      if (st != TUREEN_OK && st != TUREEN_UNSUPPORTED) return error_from_status(st, "surface.destroy");
    }
    vec.erase(vit);
    if (vec.empty()) surfaces_.erase(it);
    return Result::ok();
  }
  return Result::error(code::kNotFound, "surface.destroy: no such surface");
}

tureen_status SurfaceManager::submit_cpu(uint64_t window_id, const std::string &id, const SurfaceFrame &frame,
                                          const uint8_t *pixels, size_t len, std::string *error) {
  auto fail = [&](tureen_status st, const char *msg) {
    if (error) *error = msg;
    return st;
  };
  Record *r = find(window_id, id);
  if (!r) return fail(TUREEN_INVALID_ARGUMENT, "no such surface");
  if (!r->native || r->lost) return fail(TUREEN_UNSUPPORTED, "surface is lost");
  if (frame.width != r->width || frame.height != r->height)
    return fail(TUREEN_INVALID_ARGUMENT, "frame dimensions do not match the surface");
  if (frame.format != r->format || frame.color_space != r->color_space)
    return fail(TUREEN_INVALID_ARGUMENT, "frame format or color space does not match the surface");
  if (frame.stride < 0 || frame.width <= 0 || frame.height <= 0)
    return fail(TUREEN_INVALID_ARGUMENT, "invalid frame dimensions or stride");
  uint64_t min_stride = static_cast<uint64_t>(frame.width) * 4u;
  if (static_cast<uint64_t>(frame.stride) < min_stride)
    return fail(TUREEN_INVALID_ARGUMENT, "frame stride is smaller than width * 4");
  uint64_t needed = static_cast<uint64_t>(frame.stride) * static_cast<uint64_t>(frame.height);
  if (needed > std::numeric_limits<size_t>::max() || needed != len)
    return fail(TUREEN_INVALID_ARGUMENT, "frame byte length does not match stride * height");
  if (!pixels && needed != 0) return fail(TUREEN_INVALID_ARGUMENT, "missing pixel buffer");
  tureen_surface_frame_desc fd{};
  fd.width = frame.width;
  fd.height = frame.height;
  fd.stride = frame.stride;
  fd.format = frame.format;
  fd.color_space = frame.color_space;
  fd.sequence = frame.sequence;
  fd.timestamp_ns = frame.timestamp_ns;
  tureen_status st = tureen_pal_surface_submit_cpu(r->native, &fd, pixels, len);
  if (st != TUREEN_OK) {
    if (st == TUREEN_INVALID_ARGUMENT)
      return fail(st, "pal rejected frame descriptor");
    if (st == TUREEN_UNSUPPORTED) return fail(st, "pal cannot upload cpu frames");
    return fail(st, "pal frame submission failed");
  }
  r->has_frame = true;
  r->frames_submitted++;
  return TUREEN_OK;
}

void SurfaceManager::mark_lost(uint64_t window_id, const std::string &id, const std::string &reason) {
  Record *r = find(window_id, id);
  if (!r || r->lost) return;
  if (r->native) {
    tureen_pal_surface_destroy(r->native);
    r->native = nullptr;
  }
  r->lost = true;
  r->has_frame = false;
  json::Value payload = json::Value::object();
  payload.set("id", json::Value::string(id));
  payload.set("reason", json::Value::string(reason));
  rt_.emit(window_id, "surface.lost", payload, true);
}

void SurfaceManager::destroy_records(uint64_t window_id) {
  auto it = surfaces_.find(window_id);
  if (it == surfaces_.end()) return;
  for (auto &r : it->second) {
    if (!r) continue;
    tureen_surface *native = r->native;
    r->native = nullptr;
    if (native) tureen_pal_surface_destroy(native);
  }
  surfaces_.erase(it);
}

void SurfaceManager::document_changed(uint64_t window_id) { destroy_records(window_id); }

void SurfaceManager::window_closed(uint64_t window_id) { destroy_records(window_id); }

void SurfaceManager::window_geometry_changed(uint64_t window_id) {
  auto it = surfaces_.find(window_id);
  if (it == surfaces_.end()) return;
  for (auto &r : it->second) {
    if (!r) continue;
    compute_geometry(*r);
    apply_geometry(*r);
  }
}

}  // namespace tureen
