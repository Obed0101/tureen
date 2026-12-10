// Linux dev-only pairing transport (ADR 0006). Never link into release apps.
#pragma once

#include <openssl/ssl.h>

#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace tureen::pairing {

struct Identity {
  std::shared_ptr<SSL_CTX> ctx;
  std::string pin;
};

// Role is "host" or "device". The private key never leaves Secret Service except in memory.
std::optional<Identity> identity(const std::string &role, std::string &error);

struct Channel {
  std::shared_ptr<SSL> ssl;
  std::string pin;
  // Exactly one frame, at most 16 MiB. On failure discard the stream.
  bool send(const std::string &bytes);
  bool receive(std::string &bytes, size_t limit);
};

// Caller owns the connected blocking FD, configures timeouts and ignores SIGPIPE.
// allow runs inside the handshake. Only a host in explicit pairing mode may accept an unknown pin.
std::optional<Channel> handshake(const Identity &id, int fd, bool server,
                                 const std::function<bool(const std::string &)> &allow);

// Grants use the local role and a stable, unambiguous project identifier.
bool grant(const std::string &role, const std::string &project, const std::string &peer_pin);
bool trusted(const std::string &role, const std::string &project, const std::string &peer_pin);
bool revoke(const std::string &role, const std::string &project, const std::string &peer_pin);
std::vector<std::string> peers(const std::string &role, const std::string &project);

}  // namespace tureen::pairing
