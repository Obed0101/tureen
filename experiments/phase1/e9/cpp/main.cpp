// E9 CLI prototype, C++ (hardened build, ADR 0004). Throwaway experiment code.
//   tureen-e9 --version
//   tureen-e9 fetch <https-url> <ca.pem> <ed25519-pubkey-hex> <sig-hex> <out>
// Downloads the URL trusting only ca.pem (TLS 1.3 minimum), hashes the body
// with BLAKE3, verifies an Ed25519 signature over the 32-byte hash, then
// zstd-decompresses the body into <out>. Libraries: OpenSSL 3 (TLS, Ed25519),
// the official BLAKE3 C code, libzstd. No custom cryptography.
// The HTTP/1.1 client is minimal (Content-Length or close-delimited bodies);
// a product would use libcurl.
#include <openssl/err.h>
#include <openssl/evp.h>
#include <openssl/ssl.h>
#include <openssl/x509v3.h>
#include <zstd.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "blake3.h"

namespace {

constexpr size_t k_max_body = 256u << 20;

[[noreturn]] void fail(int code, const char *what) {
  std::fprintf(stderr, "error: %s\n", what);
  ERR_print_errors_fp(stderr);
  std::exit(code);
}

std::optional<std::vector<unsigned char>> from_hex(std::string_view s) {
  if (s.size() % 2) return std::nullopt;
  std::vector<unsigned char> out(s.size() / 2);
  for (size_t i = 0; i < out.size(); i++) {
    auto nib = [](char c) -> int {
      if (c >= '0' && c <= '9') return c - '0';
      if (c >= 'a' && c <= 'f') return c - 'a' + 10;
      if (c >= 'A' && c <= 'F') return c - 'A' + 10;
      return -1;
    };
    int hi = nib(s[2 * i]), lo = nib(s[2 * i + 1]);
    if (hi < 0 || lo < 0) return std::nullopt;
    out[i] = static_cast<unsigned char>(hi << 4 | lo);
  }
  return out;
}

struct Url {
  std::string host, port, path;
};

std::optional<Url> parse_url(std::string_view u) {
  constexpr std::string_view scheme = "https://";
  if (u.substr(0, scheme.size()) != scheme) return std::nullopt;
  u.remove_prefix(scheme.size());
  size_t slash = u.find('/');
  std::string_view hostport = u.substr(0, slash);
  Url r{std::string(hostport), "443", slash == std::string_view::npos ? "/" : std::string(u.substr(slash))};
  if (size_t colon = hostport.rfind(':'); colon != std::string_view::npos) {
    r.host = std::string(hostport.substr(0, colon));
    r.port = std::string(hostport.substr(colon + 1));
  }
  if (r.host.empty()) return std::nullopt;
  return r;
}

template <auto F>
struct Deleter {
  template <class T>
  void operator()(T *p) const { F(p); }
};
using SslCtx = std::unique_ptr<SSL_CTX, Deleter<SSL_CTX_free>>;
using Bio = std::unique_ptr<BIO, Deleter<BIO_free_all>>;

std::vector<unsigned char> https_get(const Url &u, const char *ca_file) {
  SslCtx ctx(SSL_CTX_new(TLS_client_method()));
  if (!ctx) fail(2, "SSL_CTX_new");
  SSL_CTX_set_min_proto_version(ctx.get(), TLS1_3_VERSION);
  SSL_CTX_set_verify(ctx.get(), SSL_VERIFY_PEER, nullptr);
  if (SSL_CTX_load_verify_locations(ctx.get(), ca_file, nullptr) != 1) fail(2, "load CA");
  Bio bio(BIO_new_ssl_connect(ctx.get()));
  if (!bio) fail(2, "BIO_new_ssl_connect");
  SSL *ssl = nullptr;
  BIO_get_ssl(bio.get(), &ssl);
  SSL_set_tlsext_host_name(ssl, u.host.c_str());
  if (SSL_set1_host(ssl, u.host.c_str()) != 1) fail(2, "SSL_set1_host");
  std::string target = u.host + ":" + u.port;
  BIO_set_conn_hostname(bio.get(), target.c_str());
  if (BIO_do_connect(bio.get()) != 1 || BIO_do_handshake(bio.get()) != 1) fail(4, "TLS connect");
  std::string req = "GET " + u.path + " HTTP/1.1\r\nHost: " + u.host + "\r\nConnection: close\r\n\r\n";
  if (BIO_write(bio.get(), req.data(), static_cast<int>(req.size())) != static_cast<int>(req.size())) fail(4, "write");
  std::vector<unsigned char> raw;
  std::vector<unsigned char> buf(64 * 1024);
  for (;;) {
    int n = BIO_read(bio.get(), buf.data(), static_cast<int>(buf.size()));
    if (n <= 0) break;
    if (raw.size() + static_cast<size_t>(n) > k_max_body) fail(4, "response too large");
    raw.insert(raw.end(), buf.begin(), buf.begin() + n);
  }
  std::string_view all(reinterpret_cast<const char *>(raw.data()), raw.size());
  size_t hdr_end = all.find("\r\n\r\n");
  if (hdr_end == std::string_view::npos) fail(4, "bad HTTP response");
  std::string_view head = all.substr(0, hdr_end);
  if (head.substr(0, 9) != "HTTP/1.1 " && head.substr(0, 9) != "HTTP/1.0 ") fail(4, "bad status line");
  if (head.substr(9, 3) != "200") fail(4, "HTTP status not 200");
  std::string lower(head);
  for (char &c : lower) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  if (lower.find("transfer-encoding: chunked") != std::string::npos) fail(4, "chunked bodies not supported");
  std::vector<unsigned char> body(raw.begin() + static_cast<long>(hdr_end + 4), raw.end());
  if (size_t cl = lower.find("\r\ncontent-length:"); cl != std::string::npos) {
    unsigned long long want = std::strtoull(lower.c_str() + cl + 17, nullptr, 10);
    if (want != body.size()) fail(4, "body length mismatch");
  }
  return body;
}

bool ed25519_verify(const std::vector<unsigned char> &pub, const std::vector<unsigned char> &sig,
                    const unsigned char *msg, size_t len) {
  if (pub.size() != 32 || sig.size() != 64) return false;
  std::unique_ptr<EVP_PKEY, Deleter<EVP_PKEY_free>> key(
      EVP_PKEY_new_raw_public_key(EVP_PKEY_ED25519, nullptr, pub.data(), pub.size()));
  std::unique_ptr<EVP_MD_CTX, Deleter<EVP_MD_CTX_free>> md(EVP_MD_CTX_new());
  if (!key || !md) return false;
  if (EVP_DigestVerifyInit(md.get(), nullptr, nullptr, nullptr, key.get()) != 1) return false;
  return EVP_DigestVerify(md.get(), sig.data(), sig.size(), msg, len) == 1;
}

void zstd_to_file(const std::vector<unsigned char> &in, const char *path) {
  std::unique_ptr<ZSTD_DCtx, Deleter<ZSTD_freeDCtx>> d(ZSTD_createDCtx());
  if (!d) fail(5, "ZSTD_createDCtx");
  ZSTD_DCtx_setParameter(d.get(), ZSTD_d_windowLogMax, 27);  // 128 MiB window cap
  std::unique_ptr<FILE, Deleter<std::fclose>> f(std::fopen(path, "wb"));
  if (!f) fail(5, "open output");
  std::vector<unsigned char> out(ZSTD_DStreamOutSize());
  ZSTD_inBuffer ib{in.data(), in.size(), 0};
  unsigned long long total = 0;
  size_t ret = 1;
  while (ib.pos < ib.size) {
    ZSTD_outBuffer ob{out.data(), out.size(), 0};
    ret = ZSTD_decompressStream(d.get(), &ob, &ib);
    if (ZSTD_isError(ret)) fail(5, ZSTD_getErrorName(ret));
    if (std::fwrite(out.data(), 1, ob.pos, f.get()) != ob.pos) fail(5, "write output");
    total += ob.pos;
  }
  if (ret != 0) fail(5, "truncated zstd frame");
  std::printf("size %llu\n", total);
}

}  // namespace

int main(int argc, char **argv) {
  if (argc == 2 && std::strcmp(argv[1], "--version") == 0) {
    std::printf("tureen-e9 cpp 0.0.0\n");
    return 0;
  }
  if (argc != 7 || std::strcmp(argv[1], "fetch") != 0) {
    std::fprintf(stderr, "usage: %s fetch <url> <ca.pem> <pubkey-hex> <sig-hex> <out>\n", argv[0]);
    return 64;
  }
  auto url = parse_url(argv[2]);
  auto pub = from_hex(argv[4]);
  auto sig = from_hex(argv[5]);
  if (!url || !pub || !sig) fail(64, "bad arguments");
  std::vector<unsigned char> body = https_get(*url, argv[3]);
  unsigned char hash[BLAKE3_OUT_LEN];
  blake3_hasher h;
  blake3_hasher_init(&h);
  blake3_hasher_update(&h, body.data(), body.size());
  blake3_hasher_finalize(&h, hash, sizeof hash);
  std::printf("blake3 ");
  for (unsigned char c : hash) std::printf("%02x", c);
  std::printf("\n");
  if (!ed25519_verify(*pub, *sig, hash, sizeof hash)) fail(3, "signature verification failed");
  zstd_to_file(body, argv[6]);
  return 0;
}
