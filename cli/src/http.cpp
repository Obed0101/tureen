#include "http.h"

#include <openssl/err.h>
#include <openssl/ssl.h>
#include <openssl/x509v3.h>
#if defined(_WIN32)
#include <winsock2.h>
#else
#include <sys/socket.h>
#include <sys/time.h>
#endif

#include <array>
#include <cctype>
#include <charconv>
#include <cstdlib>
#include <memory>
#include <string_view>

namespace tureen::cli::http {
namespace {

constexpr size_t kHeaderLimit = size_t{64} * 1024;

template <auto F>
struct Deleter {
  template <class T>
  void operator()(T *p) const { F(p); }
};

struct Url {
  std::string host, port, path;
};

std::optional<Url> parse_url(std::string_view u) {
  constexpr std::string_view scheme = "https://";
  if (u.substr(0, scheme.size()) != scheme) return std::nullopt;
  for (unsigned char c : u)
    if (c <= 0x20 || c == 0x7f) return std::nullopt;
  u.remove_prefix(scheme.size());
  size_t slash = u.find('/');
  std::string_view hostport = u.substr(0, slash);
  if (hostport.find('@') != std::string_view::npos) return std::nullopt;  // no credentials in URLs
  Url r{std::string(hostport), "443", slash == std::string_view::npos ? "/" : std::string(u.substr(slash))};
  if (hostport.size() && hostport.front() == '[') {
    size_t close = hostport.find(']');
    if (close == std::string_view::npos) return std::nullopt;
    r.host = std::string(hostport.substr(1, close - 1));
    if (close + 1 < hostport.size()) {
      if (hostport[close + 1] != ':') return std::nullopt;
      r.port = std::string(hostport.substr(close + 2));
    }
  } else if (size_t colon = hostport.rfind(':'); colon != std::string_view::npos) {
    r.host = std::string(hostport.substr(0, colon));
    r.port = std::string(hostport.substr(colon + 1));
  }
  if (r.host.empty() || r.port.empty() || r.port.size() > 5) return std::nullopt;
  for (char c : r.port)
    if (!std::isdigit(static_cast<unsigned char>(c))) return std::nullopt;
  if (std::stoul(r.port) == 0 || std::stoul(r.port) > 65535) return std::nullopt;
  return r;
}

std::string lower(std::string_view s) {
  std::string out(s);
  for (char &c : out) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  return out;
}

std::string header(std::string_view head_lower, std::string_view name) {
  std::string key = "\r\n" + std::string(name) + ":";
  size_t p = head_lower.find(key);
  if (p == std::string_view::npos) return {};
  p += key.size();
  size_t end = head_lower.find("\r\n", p);
  std::string_view v = head_lower.substr(p, end == std::string_view::npos ? std::string_view::npos : end - p);
  while (!v.empty() && v.front() == ' ') v.remove_prefix(1);
  while (!v.empty() && v.back() == ' ') v.remove_suffix(1);
  return std::string(v);
}

std::string ssl_error() {
  unsigned long e = ERR_get_error();
  if (!e) return {};
  std::array<char, 256> buf{};
  ERR_error_string_n(e, buf.data(), buf.size());
  return buf.data();
}

Response get_once(const Url &u, size_t max_body, int timeout_ms, std::string &location) {
  Response r;
  std::unique_ptr<SSL_CTX, Deleter<SSL_CTX_free>> ctx(SSL_CTX_new(TLS_client_method()));
  if (!ctx) {
    r.error = "TLS setup failed";
    return r;
  }
  SSL_CTX_set_min_proto_version(ctx.get(), TLS1_2_VERSION);
  SSL_CTX_set_verify(ctx.get(), SSL_VERIFY_PEER, nullptr);
  SSL_CTX_set_default_verify_paths(ctx.get());
#if defined(_WIN32) && OPENSSL_VERSION_NUMBER >= 0x30200000L
  // Windows keeps trusted roots in the system certificate store.
  SSL_CTX_load_verify_store(ctx.get(), "org.openssl.winstore://");
#endif
  if (const char *ca = std::getenv("TUREEN_CA_FILE"); ca && *ca)
    if (SSL_CTX_load_verify_locations(ctx.get(), ca, nullptr) != 1) {
      r.error = std::string("cannot load TUREEN_CA_FILE: ") + ssl_error();
      return r;
    }
  std::unique_ptr<BIO, Deleter<BIO_free_all>> bio(BIO_new_ssl_connect(ctx.get()));
  if (!bio) {
    r.error = "TLS setup failed";
    return r;
  }
  SSL *ssl = nullptr;
  BIO_get_ssl(bio.get(), &ssl);
  SSL_set_tlsext_host_name(ssl, u.host.c_str());
  if (X509_VERIFY_PARAM_set1_host(SSL_get0_param(ssl), u.host.c_str(), 0) != 1) {
    r.error = "invalid host name";
    return r;
  }
  std::string target = (u.host.find(':') != std::string::npos ? "[" + u.host + "]" : u.host) + ":" + u.port;
  BIO_set_conn_hostname(bio.get(), target.c_str());
  if (BIO_do_connect(bio.get()) != 1) {
    r.error = "cannot connect to " + target;
    return r;
  }
  int fd = -1;
  BIO_get_fd(bio.get(), &fd);
  if (fd >= 0) {
#if defined(_WIN32)
    DWORD ms = static_cast<DWORD>(timeout_ms);
    setsockopt(static_cast<SOCKET>(fd), SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char *>(&ms), sizeof ms);
    setsockopt(static_cast<SOCKET>(fd), SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char *>(&ms), sizeof ms);
#else
    timeval tv{timeout_ms / 1000, static_cast<suseconds_t>(timeout_ms % 1000) * 1000};
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
#endif
  }
  if (BIO_do_handshake(bio.get()) != 1) {
    long v = SSL_get_verify_result(ssl);
    r.error = "TLS handshake with " + u.host + " failed" +
              (v != X509_V_OK ? std::string(": ") + X509_verify_cert_error_string(v) : std::string());
    return r;
  }
  std::string host_header = u.host.find(':') != std::string::npos ? "[" + u.host + "]" : u.host;
  if (u.port != "443") host_header += ":" + u.port;
  std::string req = "GET " + u.path + " HTTP/1.1\r\nHost: " + host_header +
                    "\r\nUser-Agent: tureen\r\nAccept-Encoding: identity\r\nConnection: close\r\n\r\n";
  if (BIO_write(bio.get(), req.data(), static_cast<int>(req.size())) != static_cast<int>(req.size())) {
    r.error = "write failed";
    return r;
  }
  std::string raw;
  std::string buf(kHeaderLimit, '\0');
  const size_t cap = max_body + kHeaderLimit;
  for (;;) {
    int n = BIO_read(bio.get(), buf.data(), static_cast<int>(buf.size()));
    if (n <= 0) break;
    raw.append(buf.data(), static_cast<size_t>(n));
    if (raw.size() > cap) {
      r.error = "response larger than " + std::to_string(max_body) + " bytes";
      return r;
    }
  }
  return parse_response(raw, max_body, location);
}

}  // namespace

bool valid_url(const std::string &url) { return parse_url(url).has_value(); }

Response parse_response(const std::string &raw, size_t max_body, std::string &location) {
  Response r;
  size_t hdr_end = raw.find("\r\n\r\n");
  if (hdr_end > kHeaderLimit || hdr_end < 12 ||
      (raw.compare(0, 9, "HTTP/1.0 ") != 0 && raw.compare(0, 9, "HTTP/1.1 ") != 0)) {
    r.error = "malformed HTTP response";
    return r;
  }
  std::string head = lower(std::string_view(raw).substr(0, hdr_end));
  auto status = std::from_chars(&raw[9], &raw[12], r.status);
  if (status.ec != std::errc{} || status.ptr != &raw[12] || r.status < 100 ||
      (raw[12] != ' ' && raw[12] != '\r')) {
    r.error = "malformed HTTP status";
    return r;
  }
  if (r.status >= 300 && r.status < 400) {
    location = header(head, "location");
    // Keep the original case of the location value.
    size_t p = head.find("\r\nlocation:");
    if (p != std::string::npos) {
      size_t s = p + 11, e = raw.find("\r\n", s);
      std::string_view v = std::string_view(raw).substr(s, e - s);
      while (!v.empty() && v.front() == ' ') v.remove_prefix(1);
      while (!v.empty() && v.back() == ' ') v.remove_suffix(1);
      location = std::string(v);
    }
    return r;
  }
  std::string body = raw.substr(hdr_end + 4);
  if (header(head, "transfer-encoding") == "chunked") {
    std::string out;
    size_t pos = 0;
    for (;;) {
      size_t eol = body.find("\r\n", pos);
      if (eol == std::string::npos) {
        r.error = "truncated chunked body";
        return r;
      }
      size_t n = 0;
      const char *end = &body[eol];
      auto count = std::from_chars(&body[pos], end, n, 16);
      if (count.ec != std::errc{} || (count.ptr != end && *count.ptr != ';') ||
          n > max_body - out.size() || n > body.size() - eol - 2 ||
          (n && body.compare(eol + 2 + n, 2, "\r\n") != 0)) {
        r.error = "malformed chunked body";
        return r;
      }
      if (n == 0) {
        if (body.size() < eol + 4 || body.compare(body.size() - 2, 2, "\r\n") != 0) {
          r.error = "truncated chunk trailer";
          return r;
        }
        break;
      }
      out.append(body, eol + 2, n);
      pos = eol + 2 + n + 2;
    }
    body = std::move(out);
  } else if (std::string cl = header(head, "content-length"); !cl.empty()) {
    size_t length = 0;
    const char *end = &cl[cl.size()];
    auto count = std::from_chars(cl.data(), end, length);
    if (count.ec != std::errc{} || count.ptr != end || length != body.size()) {
      r.error = "truncated body";
      return r;
    }
  }
  if (body.size() > max_body) {
    r.error = "response larger than " + std::to_string(max_body) + " bytes";
    return r;
  }
  r.body = std::move(body);
  return r;
}

Response get(const std::string &url_in, size_t max_body, int timeout_ms) {
  std::string url = url_in;
  for (int hop = 0; hop < 6; hop++) {
    auto u = parse_url(url);
    if (!u) {
      Response r;
      r.error = "invalid HTTPS URL";
      return r;
    }
    std::string location;
    Response r = get_once(*u, max_body, timeout_ms, location);
    if (!r.error.empty() || r.status < 300 || r.status >= 400) return r;
    if (location.empty()) {
      r.error = "redirect without a location";
      return r;
    }
    if (location.front() == '/') location = "https://" + u->host + ":" + u->port + location;
    url = location;
  }
  Response r;
  r.error = "too many redirects";
  return r;
}

}  // namespace tureen::cli::http
