// Verification of minisign signatures (Ed25519; the prehashed "ED" form
// signs BLAKE2b-512 of the file, the legacy "Ed" form signs the file).
// Format: https://jedisct1.github.io/minisign/ . The primitives come from
// OpenSSL; this file only parses the format. No signing here: releases are
// signed with minisign itself.
#pragma once

#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace tureen::cli::minisign {

struct PublicKey {
  std::string key_id;  // 8 raw bytes
  std::string key;     // 32 raw bytes
};

// The base64 line of a minisign public key ("RW..."), or a whole .pub file.
std::optional<PublicKey> parse_public_key(std::string_view text);

struct Result {
  bool ok = false;
  std::string error;            // why it failed, for humans
  std::string trusted_comment;  // on success
};

// Verifies `sig_file` (the .minisig contents) over `message` with the first
// key whose id matches. Both the signature and the global signature over the
// trusted comment must verify.
Result verify(std::string_view message, std::string_view sig_file, const std::vector<PublicKey> &keys);

std::optional<std::string> base64_decode(std::string_view s);
std::string hex(std::string_view raw);

}  // namespace tureen::cli::minisign
