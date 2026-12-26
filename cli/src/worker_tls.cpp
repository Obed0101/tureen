#include "worker_tls.h"
#include "../../runtime/src/safety/checked.h"
#include "../../runtime/src/safety/certificate_time.h"

#include <arpa/inet.h>
#include <array>
#include <cstring>
#include <string_view>
#include <openssl/core_names.h>
#include <openssl/store.h>
#include <stdexcept>

namespace tureen::cli::worker {
namespace {
bool p256(EVP_PKEY *key) {
  std::array<char, 80> name{};
  return key && EVP_PKEY_is_a(key, "EC") &&
         EVP_PKEY_get_utf8_string_param(key, OSSL_PKEY_PARAM_GROUP_NAME, name.data(), name.size(), nullptr) &&
         OBJ_txt2nid(name.data()) == NID_X9_62_prime256v1;
}

int verify(X509_STORE_CTX *store, void *arg) {
  X509 *leaf = X509_STORE_CTX_get0_cert(store);
  std::array<unsigned char, EVP_MAX_MD_SIZE> digest{};
  unsigned len = 0;
  if (!safety::certificate_current(leaf) || !p256(X509_get0_pubkey(leaf))) return 0;
  // SHA-256 of the DER SubjectPublicKeyInfo; OpenSSL 4 returns it as const.
  unsigned char *der = nullptr;
  int der_len = i2d_X509_PUBKEY(X509_get_X509_PUBKEY(leaf), &der);
  bool hashed = der_len > 0 && EVP_Digest(der, static_cast<size_t>(der_len), digest.data(), &len, EVP_sha256(), nullptr) == 1;
  OPENSSL_free(der);
  if (!hashed || len != 32) return 0;
  constexpr std::string_view hex = "0123456789abcdef";
  std::string pin;
  for (unsigned i = 0; i < len; ++i) {
    pin += hex[digest.at(i) >> 4];
    pin += hex[digest.at(i) & 15];
  }
  return arg && pin == *static_cast<const std::string *>(arg);
}

void read_exact(SSL *s, safety::Span<char> remaining) {
  while (!remaining.empty()) {
    size_t got = 0;
    if (!SSL_read_ex(s, remaining.data(), remaining.size(), &got) || !got || got > remaining.size())
      throw std::runtime_error("worker read failed");
    remaining = safety::subspan(remaining, got, remaining.size() - got);
  }
}
}

Context context(const std::string &certificate, const std::string &key_uri) {
  Context ctx(SSL_CTX_new(TLS_method()), SSL_CTX_free);
  if (!ctx || !SSL_CTX_set_min_proto_version(ctx.get(), TLS1_3_VERSION) ||
      !SSL_CTX_set_max_proto_version(ctx.get(), TLS1_3_VERSION) ||
      !SSL_CTX_use_certificate_file(ctx.get(), certificate.c_str(), SSL_FILETYPE_PEM))
    throw std::runtime_error("cannot configure TLS identity");
  std::unique_ptr<OSSL_STORE_CTX, decltype(&OSSL_STORE_close)> input(
      OSSL_STORE_open(key_uri.c_str(), nullptr, nullptr, nullptr, nullptr), OSSL_STORE_close);
  bool loaded = false;
  while (input && !OSSL_STORE_eof(input.get())) {
    std::unique_ptr<OSSL_STORE_INFO, decltype(&OSSL_STORE_INFO_free)> info(
        OSSL_STORE_load(input.get()), OSSL_STORE_INFO_free);
    if (!info) break;
    if (OSSL_STORE_INFO_get_type(info.get()) != OSSL_STORE_INFO_PKEY) continue;
    std::unique_ptr<EVP_PKEY, decltype(&EVP_PKEY_free)> key(OSSL_STORE_INFO_get1_PKEY(info.get()), EVP_PKEY_free);
    loaded = p256(key.get()) && SSL_CTX_use_PrivateKey(ctx.get(), key.get());
    break;
  }
  if (!loaded || !SSL_CTX_check_private_key(ctx.get())) throw std::runtime_error("cannot load P-256 identity");
  SSL_CTX_set_session_cache_mode(ctx.get(), SSL_SESS_CACHE_OFF);
  SSL_CTX_set_options(ctx.get(), SSL_OP_NO_TICKET);
  SSL_CTX_set_verify(ctx.get(), SSL_VERIFY_PEER | SSL_VERIFY_FAIL_IF_NO_PEER_CERT, nullptr);
  return ctx;
}

// One handshake at a time per context. The pin remains live through the handshake.
Session authenticate(SSL_CTX *ctx, int fd, const std::string &pin, bool server) {
  auto expected = pin;
  SSL_CTX_set_cert_verify_callback(ctx, verify, &expected);
  // Keep verification fail-closed after the handshake, without retaining a stack address.
  struct ClearPin {
    SSL_CTX *context;
    ~ClearPin() { SSL_CTX_set_cert_verify_callback(context, verify, nullptr); }
  } clear{ctx};
  Session s(SSL_new(ctx), SSL_free);
  if (!s || !SSL_set_fd(s.get(), fd) || (server ? SSL_accept(s.get()) : SSL_connect(s.get())) != 1)
    throw std::runtime_error("mutual TLS authentication failed");
  return s;
}

void send_frame(SSL *s, const std::string &data) {
  if (data.size() > UINT32_MAX) throw std::runtime_error("oversize worker frame");
  uint32_t n = htonl(static_cast<uint32_t>(data.size()));
  size_t done = 0;
  if (!SSL_write_ex(s, &n, sizeof(n), &done) || done != sizeof(n) ||
      (!data.empty() && (!SSL_write_ex(s, data.data(), data.size(), &done) || done != data.size())))
    throw std::runtime_error("worker write failed");
}
std::string receive_frame(SSL *s, size_t limit) {
  std::array<char, sizeof(uint32_t)> header{};
  read_exact(s, header);
  uint32_t n;
  std::memcpy(&n, header.data(), sizeof n);
  n = ntohl(n);
  if (n > limit) throw std::runtime_error("oversize worker frame");
  std::string data(n, '\0');
  read_exact(s, data);
  return data;
}
}
