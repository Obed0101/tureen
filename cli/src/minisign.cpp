#include "minisign.h"
#include "../../runtime/src/safety/byte_view.h"

#include <openssl/evp.h>

#include <memory>
#include <array>

namespace tureen::cli::minisign {
namespace {

template <auto F>
struct Deleter {
  template <class T>
  void operator()(T *p) const { F(p); }
};

const unsigned char *evp_bytes(std::string_view bytes) {
  return safety::pal_data(bytes);
}

bool ed25519_verify(const std::string &pub, std::string_view sig, std::string_view msg) {
  if (pub.size() != 32 || sig.size() != 64) return false;
  std::unique_ptr<EVP_PKEY, Deleter<EVP_PKEY_free>> key(EVP_PKEY_new_raw_public_key(
      EVP_PKEY_ED25519, nullptr, evp_bytes(pub), pub.size()));
  std::unique_ptr<EVP_MD_CTX, Deleter<EVP_MD_CTX_free>> md(EVP_MD_CTX_new());
  if (!key || !md) return false;
  if (EVP_DigestVerifyInit(md.get(), nullptr, nullptr, nullptr, key.get()) != 1) return false;
  return EVP_DigestVerify(md.get(), evp_bytes(sig), sig.size(), evp_bytes(msg), msg.size()) == 1;
}

std::optional<std::string> blake2b512(std::string_view msg) {
  std::array<unsigned char, 64> out{};
  unsigned int n = 0;
  if (EVP_Digest(msg.data(), msg.size(), out.data(), &n, EVP_blake2b512(), nullptr) != 1 || n != out.size())
    return std::nullopt;
  return std::string(out.begin(), out.end());
}

std::vector<std::string_view> lines(std::string_view s) {
  std::vector<std::string_view> out;
  while (!s.empty()) {
    size_t nl = s.find('\n');
    std::string_view l = s.substr(0, nl);
    if (!l.empty() && l.back() == '\r') l.remove_suffix(1);
    out.push_back(l);
    if (nl == std::string_view::npos) break;
    s.remove_prefix(nl + 1);
  }
  return out;
}

}  // namespace

std::optional<std::string> base64_decode(std::string_view s) {
  auto val = [](char c) -> int {
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    if (c == '+') return 62;
    if (c == '/') return 63;
    return -1;
  };
  if (s.size() % 4) return std::nullopt;
  std::string out;
  for (size_t i = 0; i < s.size(); i += 4) {
    std::array<int, 4> v{};
    int pad = 0;
    for (size_t j = 0; j < v.size(); j++) {
      char c = s[i + j];
      if (c == '=' && i + 4 == s.size() && j >= 2) {
        pad++;
      } else {
        if (pad) return std::nullopt;
        v.at(j) = val(c);
        if (v.at(j) < 0) return std::nullopt;
      }
    }
    uint32_t n = static_cast<uint32_t>(v[0] << 18 | v[1] << 12 | v[2] << 6 | v[3]);
    out.push_back(static_cast<char>(n >> 16));
    if (pad < 2) out.push_back(static_cast<char>(n >> 8 & 0xff));
    if (pad < 1) out.push_back(static_cast<char>(n & 0xff));
  }
  return out;
}

std::string hex(std::string_view raw) {
  constexpr std::string_view d = "0123456789abcdef";
  std::string out;
  for (unsigned char c : raw) {
    out.push_back(d[c >> 4]);
    out.push_back(d[c & 15]);
  }
  return out;
}

std::optional<PublicKey> parse_public_key(std::string_view text) {
  std::string_view b64 = text;
  for (std::string_view l : lines(text))
    if (!l.empty() && l.rfind("untrusted comment:", 0) != 0) {
      b64 = l;
      break;
    }
  while (!b64.empty() && (b64.back() == ' ' || b64.back() == '\n' || b64.back() == '\r')) b64.remove_suffix(1);
  auto raw = base64_decode(b64);
  if (!raw || raw->size() != 42 || raw->substr(0, 2) != "Ed") return std::nullopt;
  return PublicKey{raw->substr(2, 8), raw->substr(10, 32)};
}

Result verify(std::string_view message, std::string_view sig_file, const std::vector<PublicKey> &keys) {
  Result r;
  if (sig_file.size() > 8192) {
    r.error = "signature file too large";
    return r;
  }
  auto ls = lines(sig_file);
  if (ls.size() < 4 || ls[0].rfind("untrusted comment:", 0) != 0 || ls[2].rfind("trusted comment: ", 0) != 0) {
    r.error = "malformed minisign signature";
    return r;
  }
  auto sig = base64_decode(ls[1]);
  auto global = base64_decode(ls[3]);
  if (!sig || sig->size() != 74 || !global || global->size() != 64) {
    r.error = "malformed minisign signature";
    return r;
  }
  std::string alg = sig->substr(0, 2), key_id = sig->substr(2, 8), signature = sig->substr(10, 64);
  if (alg != "ED" && alg != "Ed") {
    r.error = "unsupported signature algorithm";
    return r;
  }
  const PublicKey *key = nullptr;
  for (const PublicKey &k : keys)
    if (k.key_id == key_id) key = &k;
  if (!key) {
    std::string id(key_id.rbegin(), key_id.rend());  // minisign prints ids big endian
    r.error = "signed by key " + hex(id) + ", which this build of tureen does not trust";
    return r;
  }
  std::optional<std::string> digest;
  if (alg == "ED") {
    digest = blake2b512(message);
    if (!digest) {
      r.error = "BLAKE2b-512 not available";
      return r;
    }
  }
  if (!ed25519_verify(key->key, signature, digest ? std::string_view(*digest) : message)) {
    r.error = "signature does not match the content";
    return r;
  }
  std::string_view comment = ls[2].substr(17);
  std::string global_msg = signature + std::string(comment);
  if (!ed25519_verify(key->key, *global, global_msg)) {
    r.error = "trusted comment signature does not match";
    return r;
  }
  r.ok = true;
  r.trusted_comment = std::string(comment);
  return r;
}

}  // namespace tureen::cli::minisign
