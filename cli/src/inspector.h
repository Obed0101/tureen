// Optional, read-only browser transport. Only the session owner can obtain
// the fragment URL over the existing user-only control socket.
#pragma once

#include <functional>
#include <string>
#include "json.h"

namespace tureen::cli {
using InspectReply = std::function<void(bool, const json::Value &)>;
using InspectQuery = std::function<void(const json::Value &, InspectReply)>;
#ifdef TUREEN_INSPECTOR
class Inspector {
 public:
  ~Inspector();
  std::string open(InspectQuery query);
  void tick();
 private:
  void *server_ = nullptr;
  std::string authority_, bearer_, assets_;
  InspectQuery query_;
  unsigned pending_ = 0;
};
#endif
}  // namespace tureen::cli
