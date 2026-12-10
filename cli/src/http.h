// Minimal HTTPS GET for runtime downloads: OpenSSL, TLS 1.2 or later with
// certificate and host name checks, redirects to https only, Content-Length
// or chunked bodies, a size cap and a timeout. Trust in the content comes
// from signatures and hashes (store.cpp), not from the server.
//
// Certificates: the system store, plus the PEM file in TUREEN_CA_FILE when
// set (private mirrors and tests).
#pragma once

#include <optional>
#include <string>

namespace tureen::cli::http {

struct Response {
  int status = 0;
  std::string body;
  std::string error;  // transport error; empty when a response arrived
};

Response parse_response(const std::string &raw, size_t max_body, std::string &location);
bool valid_url(const std::string &url);
Response get(const std::string &url, size_t max_body, int timeout_ms = 60000);

}  // namespace tureen::cli::http
