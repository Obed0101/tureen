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
      auto seq = *v.get("seq")->as_int();
      if (seq < since || (!window.empty() && v.get("window")->text() != window)) continue;
      auto &kind = v.get("kind")->text();
      if ((panel == "ipc" && kind == "event") || (panel == "permissions" && !v.get("decision")) ||
          (panel == "events" && kind != "event")) continue;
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
