// Dev-runtime-only CPU test pattern producer. Compiled into the dev runtime
// and preview runtime only; release profiles never contain it.
#include "surface_test_producer.h"

#include <algorithm>
#include <vector>

#include "runtime.h"
#include "surface.h"

namespace tureen::dev {

void SurfaceTestProducer::start(Runtime &rt) {
  if (running_) return;
  rt_ = &rt;
  running_ = true;
  timer_ = tureen_pal_timer_start(33, on_timer, this);
}

void SurfaceTestProducer::stop() {
  running_ = false;
  if (timer_) tureen_pal_timer_cancel(timer_);
  timer_ = 0;
  rt_ = nullptr;
}

void SurfaceTestProducer::on_timer(void *arg) {
  auto *self = static_cast<SurfaceTestProducer *>(arg);
  if (!self || !self->running_) return;
  self->timer_ = 0;
  self->tick();
  if (self->running_ && self->rt_) self->timer_ = tureen_pal_timer_start(33, on_timer, self);
}

void SurfaceTestProducer::tick() {
  if (!rt_) return;
  auto *manager = rt_->surface_manager();
  if (!manager) return;
  tick_count_++;
  for (const auto &window : rt_->windows()) {
    auto list = manager->list(window.id);
    for (const auto &info : list) {
      if (info.lost || !info.visible || info.width <= 0 || info.height <= 0) continue;
      uint64_t bytes = static_cast<uint64_t>(info.width) * static_cast<uint64_t>(info.height) * 4u;
      if (bytes == 0 || bytes > (256u << 20)) continue;
      int stride = info.width * 4;
      std::vector<uint8_t> pixels(static_cast<size_t>(bytes));
      bool bgra = info.format == TUREEN_SURFACE_FORMAT_BGRA8;
      uint8_t bar = static_cast<uint8_t>((tick_count_ * 7u) & 0xffu);
      for (int y = 0; y < info.height; ++y) {
        uint8_t *row = pixels.data() + static_cast<size_t>(y) * static_cast<size_t>(stride);
        for (int x = 0; x < info.width; ++x) {
          uint8_t r = static_cast<uint8_t>((x * 255) / std::max(1, info.width - 1));
          uint8_t g = static_cast<uint8_t>((y * 255) / std::max(1, info.height - 1));
          uint8_t b = ((x + y + static_cast<int>(bar)) & 0x80) ? 220 : 40;
          uint8_t *p = row + static_cast<size_t>(x) * 4u;
          p[0] = bgra ? b : r;
          p[1] = g;
          p[2] = bgra ? r : b;
          p[3] = 255;
        }
      }
      SurfaceFrame frame;
      frame.width = info.width;
      frame.height = info.height;
      frame.stride = stride;
      frame.format = info.format;
      frame.color_space = info.color_space;
      auto key = std::make_pair(window.id, info.id);
      frame.sequence = ++sequences_[key];
      frame.timestamp_ns = 0;
      manager->submit_cpu(window.id, info.id, frame, pixels.data(), pixels.size());
    }
  }
}

}  // namespace tureen::dev
