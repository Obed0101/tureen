// Dev-only metadata. Keep a byte bound as well as a record bound.
#pragma once

#include <algorithm>
#include <deque>
#include "json.h"

namespace tureen::dev {
class History {
 public:
  explicit History(size_t entries = 10000, size_t bytes = 50u << 20) : entries_(entries), bytes_(bytes) {}
  void add(json::Value v) {
    v.set("seq", json::Value::number(next_++));
    auto size = json::write(v).size();
    rows_.emplace_back(std::move(v), size);
    used_ += size;
    while (rows_.size() > entries_ || used_ > bytes_) {
      used_ -= rows_.front().second;
      rows_.pop_front();
    }
  }

  json::Value query(std::string_view panel, std::string_view window, int64_t since, size_t limit) const {
    auto entries = json::Value::array();
    auto first = next_ - static_cast<int64_t>(rows_.size());
    int64_t cursor = next_;
    for (auto &row : rows_) {
      const auto &v = row.first;
      const auto *seqv = v.get("seq");
      if (!seqv || !seqv->is_number()) continue;
      auto seq = seqv->as_int().value_or(-1);
      if (seq < 0) continue;
      if (seq < since) continue;
      if (!window.empty()) {
        const auto *wv = v.get("window");
        if (!wv || !wv->is_string() || wv->text() != window) continue;
      }
      const auto *kindv = v.get("kind");
      if (!kindv || !kindv->is_string()) continue;
      const std::string &kind = kindv->text();
      if (panel == "plugins") {
        if (kind != "plugin") continue;
      } else if (panel == "events") {
        if (kind != "event") continue;
      } else if ((panel == "ipc" && kind == "event") || (panel == "permissions" && !v.get("decision"))) {
        continue;
      }
      if (entries.items().size() == limit) { cursor = seq; break; }
      entries.push(v);
    }
    auto out = json::Value::object();
    out.set("entries", std::move(entries));
    out.set("cursor", json::Value::number(cursor));
    out.set("dropped", json::Value::number(std::max<int64_t>(0, first - std::max<int64_t>(1, since))));
    return out;
  }
 private:
  std::deque<std::pair<json::Value, size_t>> rows_;
  size_t entries_, bytes_, used_ = 0;
  int64_t next_ = 1;
};
}  // namespace tureen::dev
