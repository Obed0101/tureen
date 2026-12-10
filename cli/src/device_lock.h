#pragma once

#include <chrono>
#include <string>

namespace tureen::cli {

// Owned by the session host's single dispatch thread. This is coordination
// between processes of the local user, not authentication of that user.
struct DeviceLock {
  using Clock = std::chrono::steady_clock;
  std::string owner, label;
  Clock::time_point expires{};

  bool claim(const std::string &client, const std::string &name, bool release,
             Clock::time_point now = Clock::now()) {
    if (now < expires && !owner.empty() && owner != client) return false;
    owner = release ? "" : client;
    label = release ? "" : name;
    expires = now + std::chrono::seconds(60);
    return true;
  }
};

}  // namespace tureen::cli
