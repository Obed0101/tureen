// Runtime-owned native surface state (ADR 0017, specs/core/NATIVE_SURFACES.md).
// The page controls only geometry, visibility, z-order and lifecycle through
// surface.* operations. Trusted in-process producers submit CPU frames through
// submit_cpu(); no page operation reaches the frame sink.
#pragma once

#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "json.h"
#include "runtime.h"
#include "tureen/pal_surface.h"

namespace tureen {

struct SurfaceRect {
  double x = 0, y = 0, width = 0, height = 0;
};

struct SurfaceCreateRequest {
  std::string id;
  int width = 0, height = 0;
  int format = TUREEN_SURFACE_FORMAT_BGRA8;
  int color_space = TUREEN_SURFACE_COLOR_SPACE_SRGB;
  SurfaceRect rect;
  double corner_radius = 0;
  bool visible = true;
  int z = 0;
};

struct SurfaceFrame {
  int width = 0, height = 0, stride = 0;
  int format = TUREEN_SURFACE_FORMAT_BGRA8;
  int color_space = TUREEN_SURFACE_COLOR_SPACE_SRGB;
  uint64_t sequence = 0;
  uint64_t timestamp_ns = 0;
};

struct SurfaceInfo {
  std::string id;
  SurfaceRect rect;          // clipped to the window content bounds
  double corner_radius = 0;  // clamped to half the shorter side
  int width = 0, height = 0; // frame pixels
  int format = TUREEN_SURFACE_FORMAT_BGRA8;
  int color_space = TUREEN_SURFACE_COLOR_SPACE_SRGB;
  bool visible = true;
  int z = 0;
  bool has_frame = false;
  bool lost = false;
  uint64_t frames_submitted = 0;
};

struct SurfaceBackend {
  std::string name;
  bool gpu = false;
  bool cpu_frames = false;
  bool gpu_import = false;
  bool transparent = false;
};

struct SurfaceCapabilities {
  bool available = false;
  std::string reason;
  std::vector<SurfaceBackend> backends;
  std::vector<std::string> formats{"bgra8", "rgba8"};
  std::vector<std::string> color_spaces{"srgb"};
  int max_surfaces = 8;
  int max_width = 16384;
  int max_height = 16384;
  bool corner_radius = true;
};

// Parses a JSON number token (integer or fractional) and rejects non-finite values.
bool surface_number(const json::Value &v, double *out);

class SurfaceManager {
 public:
  static constexpr int kMaxSurfaces = 8;
  static constexpr int kMaxDimension = 16384;
  static constexpr uint64_t kMaxPixels = 33554432;  // 8192 x 4096
  static constexpr int kMaxZ = 64;

  explicit SurfaceManager(Runtime &rt);
  ~SurfaceManager();

  SurfaceCapabilities capabilities(uint64_t window_id) const;
  std::vector<SurfaceInfo> list(uint64_t window_id) const;
  json::Value metadata(uint64_t window_id) const;  // list() as JSON array

  Result create(uint64_t window_id, const SurfaceCreateRequest &req);
  Result set_rect(uint64_t window_id, const std::string &id, const SurfaceRect &rect,
                  const std::optional<double> &corner_radius);
  Result set_visible(uint64_t window_id, const std::string &id, bool visible);
  Result set_z(uint64_t window_id, const std::string &id, int z);
  Result destroy(uint64_t window_id, const std::string &id);

  // Trusted in-process frame sink (first slice: main thread only). Returns
  // TUREEN_OK when the PAL accepted the frame. Validates the descriptor and
  // byte length again before any PAL call.
  tureen_status submit_cpu(uint64_t window_id, const std::string &id, const SurfaceFrame &frame,
                           const uint8_t *pixels, size_t len, std::string *error = nullptr);

  // Clears the last frame and emits surface.lost at most once per surface.
  void mark_lost(uint64_t window_id, const std::string &id, const std::string &reason);

  // Lifecycle hooks from Runtime. Destroy every surface deterministically
  // without emitting events to a new document or a closing window.
  void document_changed(uint64_t window_id);
  void window_closed(uint64_t window_id);
  void window_geometry_changed(uint64_t window_id);

  static bool valid_id(const std::string &id);
  static json::Value info_json(const SurfaceInfo &info);

 private:
  struct Record {
    std::string id;
    uint64_t window_id = 0;
    tureen_surface *native = nullptr;
    int width = 0, height = 0;
    int format = TUREEN_SURFACE_FORMAT_BGRA8;
    int color_space = TUREEN_SURFACE_COLOR_SPACE_SRGB;
    SurfaceRect requested_rect;
    SurfaceRect rect;  // effective, clipped
    double requested_corner_radius = 0;
    double corner_radius = 0;  // effective, clamped
    bool visible = true;
    int z = 0;
    uint64_t order = 0;
    bool has_frame = false;
    bool lost = false;
    uint64_t frames_submitted = 0;
  };

  Record *find(uint64_t window_id, const std::string &id);
  const Record *find(uint64_t window_id, const std::string &id) const;
  void compute_geometry(Record &r) const;
  bool apply_geometry(Record &r);
  void destroy_records(uint64_t window_id);
  static SurfaceInfo info_of(const Record &r);
  static Result error_from_status(tureen_status s, const char *what);

  Runtime &rt_;
  std::map<uint64_t, std::vector<std::unique_ptr<Record>>> surfaces_;
  uint64_t next_order_ = 1;
};

}  // namespace tureen
