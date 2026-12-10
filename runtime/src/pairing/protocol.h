#pragma once
#include <cstdint>
#include <optional>
#include <string>

namespace tureen::pairing {
struct Offer {
  std::string pin, secret, endpoint, project;
  int64_t expires;
  std::string encode() const;
};
bool valid_pin(const std::string &s);
bool valid_endpoint(const std::string &s);
std::optional<Offer> parse_offer(const std::string &text, int64_t now);
// A successful proof burns the offer, even when confirmation is declined.
class Invitation {
 public:
  explicit Invitation(Offer offer) : offer_(std::move(offer)) {}
  bool consume(const std::string &proof, int64_t now);
 private:
  Offer offer_;
  bool used_ = false;
};
int tcp(const std::string &endpoint, bool listen);
void timeout(int fd, int seconds);
bool confirm(const std::string &prompt);
std::string random_id();
class Advertisement {
 public:
  Advertisement(int port, bool enabled);
  ~Advertisement();
  Advertisement(const Advertisement &) = delete;
 private:
  int child_ = -1;
};
}
