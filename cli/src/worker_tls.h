// TLS transport for already provisioned identities. No discovery or TOFU.
#pragma once
#include <memory>
#include <string>
#include <openssl/ssl.h>

namespace tureen::cli::worker {
using Context = std::unique_ptr<SSL_CTX, decltype(&SSL_CTX_free)>;
using Session = std::unique_ptr<SSL, decltype(&SSL_free)>;
Context context(const std::string &certificate, const std::string &key_uri);
Session authenticate(SSL_CTX *ctx, int fd, const std::string &pin, bool server);
void send_frame(SSL *ssl, const std::string &data);
std::string receive_frame(SSL *ssl, size_t limit);
}
