#include "channel.h"

#include <arpa/inet.h>
#include <dirent.h>
#include <fcntl.h>
#include <libsecret/secret.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

#include <openssl/buffer.h>
#include <openssl/core_names.h>
#include <openssl/err.h>
#include <openssl/pem.h>
#include <openssl/rand.h>

#include <algorithm>
#include <array>
#include <iterator>
#include <string_view>
#include "../safety/checked.h"
#include "../safety/certificate_time.h"
#include <cstdlib>
#include <cstring>
#include <filesystem>

namespace tureen::pairing {
namespace {
constexpr size_t k_frame_limit = 16u << 20;

template <typename T, auto Release> struct Free {
  void operator()(T *p) const { if (p) Release(p); }
};
template <typename T, auto Release> using Owner = std::unique_ptr<T, Free<T, Release>>;
using Key = Owner<EVP_PKEY, EVP_PKEY_free>;
using Cert = Owner<X509, X509_free>;
using Bio = Owner<BIO, BIO_free>;

struct Fd {
  int n = -1;
  explicit Fd(int f = -1) : n(f) {}
  Fd(const Fd &) = delete;
  Fd(Fd &&f) noexcept : n(f.n) { f.n = -1; }
  ~Fd() { if (n >= 0) close(n); }
};

bool is_role(const std::string &s) { return s == "host" || s == "device"; }
bool is_pin(const std::string &s) {
  return s.size() == 64 && s.find_first_not_of("0123456789abcdef") == std::string::npos;
}

std::string digest(const void *data, size_t len) {
  std::array<unsigned char, EVP_MAX_MD_SIZE> hash;
  unsigned int n = 0;
  if (EVP_Digest(data, len, hash.data(), &n, EVP_sha256(), nullptr) != 1 || n != 32) return {};
  constexpr std::string_view hex = "0123456789abcdef";
  std::string out;
  out.reserve(64);
  for (unsigned i = 0; i < n; ++i) {
    const auto byte = hash.at(i);
    out.push_back(hex[byte >> 4]);
    out.push_back(hex[byte & 15]);
  }
  return out;
}

std::string spki(X509 *cert) {
  unsigned char *der = nullptr;
  int len = i2d_X509_PUBKEY(X509_get_X509_PUBKEY(cert), &der);
  auto pin = len > 0 ? digest(der, static_cast<size_t>(len)) : std::string{};
  OPENSSL_free(der);
  return pin;
}

bool p256(EVP_PKEY *key) {
  std::array<char, 80> group{};
  size_t len;
  return key && EVP_PKEY_is_a(key, "EC") &&
         EVP_PKEY_get_utf8_string_param(key, OSSL_PKEY_PARAM_GROUP_NAME, group.data(), group.size(), &len) == 1 &&
         OBJ_txt2nid(group.data()) == NID_X9_62_prime256v1;
}

bool owned(int fd, mode_t mode) {
  struct stat st{};
  return fd >= 0 && fstat(fd, &st) == 0 && st.st_uid == geteuid() &&
         (st.st_mode & (S_IFMT | 07777)) == mode;
}

Fd state_dir(std::string *scope = nullptr) {
  const char *base = getenv("XDG_DATA_HOME");
  const char *home = getenv("HOME");
  std::filesystem::path path;
  if (base && *base == '/') path = base;
  else if (home && *home == '/') path = std::filesystem::path(home) / ".local" / "share";
  else return Fd{};
  std::error_code ec;
  std::filesystem::create_directories(path, ec);
  if (ec) return Fd{};
  path /= "tureen-pairing";
  if (mkdir(path.c_str(), 0700) != 0 && errno != EEXIST) return Fd{};
  Fd fd(open(path.c_str(), O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC | O_RDONLY));
  if (!owned(fd.n, S_IFDIR | 0700)) return Fd{};
  if (scope) {
    auto canonical = std::filesystem::canonical(path, ec);
    if (ec) return Fd{};
    const auto &name = canonical.native();
    *scope = digest(name.data(), name.size());
    if (scope->empty()) return Fd{};
  }
  return fd;
}

std::string prefix(const std::string &role, const std::string &project) {
  if (!is_role(role) || project.empty() || project.size() > 4096) return {};
  auto hash = digest(project.data(), project.size());
  return hash.empty() ? std::string{} : role + "-" + hash + "-";
}

const SecretSchema k_schema = [] {
  SecretSchema schema{};
  schema.name = "org.tureen.DevelopmentIdentity";
  safety::Span<SecretSchemaAttribute> attributes(schema.attributes);
  safety::at(attributes, 0) = {"role", SECRET_SCHEMA_ATTRIBUTE_STRING};
  safety::at(attributes, 1) = {"scope", SECRET_SCHEMA_ATTRIBUTE_STRING};
  return schema;
}();

Key private_key(const std::string &role, std::string &error) {
  std::string scope;
  auto state = state_dir(&scope);
  error = "cannot lock the private pairing directory";
  if (state.n < 0 || flock(state.n, LOCK_EX) != 0) return {};
  GError *failure = nullptr;
  error = "Secret Service is unavailable or locked";
  Owner<gchar, secret_password_free> pem(secret_password_lookup_sync(
      &k_schema, nullptr, &failure, "role", role.c_str(), "scope", scope.c_str(), nullptr));
  if (failure) { g_error_free(failure); return {}; }
  if (pem) {
    error = "invalid private identity in Secret Service";
    if (strnlen(pem.get(), 4097) > 4096) return {};
    Bio bio(BIO_new_mem_buf(pem.get(), -1));
    // An encrypted PEM is not valid here. Never ask for a passphrase via the terminal.
    auto no_password = [](char *, int, int, void *) { return 0; };
    return Key(bio ? PEM_read_bio_PrivateKey(bio.get(), nullptr, no_password, nullptr) : nullptr);
  }
  error = "could not create a P-256 identity";
  Key key(EVP_PKEY_Q_keygen(nullptr, nullptr, "EC", "prime256v1"));
  Bio bio(BIO_new(BIO_s_secmem()));
  if (!key || !bio || PEM_write_bio_PrivateKey(bio.get(), key.get(), nullptr, nullptr, 0, nullptr, nullptr) != 1 ||
      BIO_write(bio.get(), "", 1) != 1) return {};
  char *bytes = nullptr;
  if (BIO_get_mem_data(bio.get(), &bytes) <= 1 || !bytes) return {};
  error = "could not persist the private identity in Secret Service";
  bool ok = secret_password_store_sync(&k_schema, SECRET_COLLECTION_DEFAULT, "Tureen development identity",
                                       bytes, nullptr, &failure, "role", role.c_str(), "scope", scope.c_str(), nullptr);
  if (failure) g_error_free(failure);
  return ok ? std::move(key) : Key{};
}

Cert certificate(EVP_PKEY *key, const std::string &role) {
  Cert cert(X509_new());
  std::array<unsigned char, 16> serial;
  if (!cert || RAND_bytes(serial.data(), static_cast<int>(serial.size())) != 1) return {};
  serial[0] |= 1;
  Owner<BIGNUM, BN_free> number(BN_bin2bn(serial.data(), static_cast<int>(serial.size()), nullptr));
  // OpenSSL 4 returns a const subject; build the name and let the setters copy it.
  Owner<X509_NAME, X509_NAME_free> name(X509_NAME_new());
  const std::vector<unsigned char> common_name(role.begin(), role.end());
  if (!name || !number || !BN_to_ASN1_INTEGER(number.get(), X509_get_serialNumber(cert.get())) ||
      X509_set_version(cert.get(), 2) != 1 ||
      !X509_gmtime_adj(X509_getm_notBefore(cert.get()), -300) ||
      !X509_gmtime_adj(X509_getm_notAfter(cert.get()), 86400L * 30) ||
      X509_set_pubkey(cert.get(), key) != 1 ||
      X509_NAME_add_entry_by_txt(name.get(), "CN", MBSTRING_ASC, common_name.data(),
                                 static_cast<int>(common_name.size()), -1, 0) != 1 ||
      X509_set_subject_name(cert.get(), name.get()) != 1 || X509_set_issuer_name(cert.get(), name.get()) != 1 || X509_sign(cert.get(), key, EVP_sha256()) <= 0) return {};
  return cert;
}

struct Verification {
  const std::function<bool(const std::string &)> &allow;
  std::string pin;
};

int verify(X509_STORE_CTX *store, void *) {
  auto *ssl = static_cast<SSL *>(X509_STORE_CTX_get_ex_data(store, SSL_get_ex_data_X509_STORE_CTX_idx()));
  auto *v = ssl ? static_cast<Verification *>(SSL_get_app_data(ssl)) : nullptr;
  X509 *leaf = X509_STORE_CTX_get0_cert(store);
  auto *key = leaf ? X509_get0_pubkey(leaf) : nullptr;
  X509_STORE_CTX_set_error(store, X509_V_ERR_CERT_REJECTED);
  if (!v || !p256(key) || X509_NAME_cmp(X509_get_issuer_name(leaf), X509_get_subject_name(leaf)) != 0 ||
      !safety::certificate_current(leaf) ||
      X509_verify(leaf, key) != 1) return 0;
  v->pin = spki(leaf);
  if (v->pin.empty() || !v->allow(v->pin)) return 0;
  X509_STORE_CTX_set_error(store, X509_V_OK);
  return 1;
}

bool read_all(SSL *ssl, safety::Span<char> out) {
  while (!out.empty()) {
    size_t received = 0;
    if (SSL_read_ex(ssl, out.data(), out.size(), &received) != 1 || !received || received > out.size()) return false;
    out = safety::subspan(out, received, out.size() - received);
  }
  return true;
}
}  // namespace

std::optional<Identity> identity(const std::string &role, std::string &error) {
  if (!is_role(role)) { error = "invalid pairing identity role"; return {}; }
  auto key = private_key(role, error);
  if (!key) return {};
  error = "invalid pairing identity or TLS configuration";
  if (!p256(key.get())) return {};
  auto cert = certificate(key.get(), role);
  std::shared_ptr<SSL_CTX> ctx(SSL_CTX_new(TLS_method()), SSL_CTX_free);
  if (!ctx || !cert || SSL_CTX_set_min_proto_version(ctx.get(), TLS1_3_VERSION) != 1 ||
      SSL_CTX_set_max_proto_version(ctx.get(), TLS1_3_VERSION) != 1 ||
      SSL_CTX_set1_sigalgs_list(ctx.get(), "ecdsa_secp256r1_sha256") != 1 ||
      SSL_CTX_set_num_tickets(ctx.get(), 0) != 1 ||
      SSL_CTX_use_cert_and_key(ctx.get(), cert.get(), key.get(), nullptr, 1) != 1) return {};
  SSL_CTX_set_session_cache_mode(ctx.get(), SSL_SESS_CACHE_OFF);
  SSL_CTX_set_options(ctx.get(), SSL_OP_NO_TICKET | SSL_OP_NO_COMPRESSION);
  SSL_CTX_set_max_cert_list(ctx.get(), 16384);
  SSL_CTX_set_verify(ctx.get(), SSL_VERIFY_PEER | SSL_VERIFY_FAIL_IF_NO_PEER_CERT, nullptr);
  SSL_CTX_set_cert_verify_callback(ctx.get(), verify, nullptr);
  auto pin = spki(cert.get());
  if (pin.empty()) return {};
  error.clear();
  return Identity{std::move(ctx), std::move(pin)};
}

std::optional<Channel> handshake(const Identity &id, int fd, bool server,
                                 const std::function<bool(const std::string &)> &allow) {
  if (!id.ctx || !allow || fd < 0) return {};
  ERR_clear_error();
  std::shared_ptr<SSL> ssl(SSL_new(id.ctx.get()), SSL_free);
  Verification v{allow, {}};
  if (!ssl || SSL_set_fd(ssl.get(), fd) != 1 || SSL_set_app_data(ssl.get(), &v) != 1) return {};
  int ok = server ? SSL_accept(ssl.get()) : SSL_connect(ssl.get());
  SSL_set_app_data(ssl.get(), nullptr);
  if (ok != 1 || SSL_get_verify_result(ssl.get()) != X509_V_OK || v.pin.empty()) return {};
  return Channel{std::move(ssl), std::move(v.pin)};
}

bool Channel::send(const std::string &bytes) {
  if (bytes.size() > k_frame_limit) return false;
  uint32_t len = htonl(static_cast<uint32_t>(bytes.size()));
  size_t sent;
  return SSL_write_ex(ssl.get(), &len, sizeof len, &sent) == 1 && sent == sizeof len &&
         (bytes.empty() || (SSL_write_ex(ssl.get(), bytes.data(), bytes.size(), &sent) == 1 && sent == bytes.size()));
}

bool Channel::receive(std::string &bytes, size_t limit) {
  std::array<char, 4> header;
  if (!read_all(ssl.get(), header)) return false;
  size_t len = 0;
  for (unsigned char byte : header) len = (len << 8) | byte;
  if (len > std::min(limit, k_frame_limit)) return false;
  bytes.resize(len);
  return read_all(ssl.get(), bytes);
}

bool trusted(const std::string &role, const std::string &project, const std::string &pin) {
  auto p = prefix(role, project);
  if (p.empty() || !is_pin(pin)) return false;
  auto dir = state_dir();
  Fd file(openat(dir.n, (p + pin).c_str(), O_RDONLY | O_NONBLOCK | O_NOFOLLOW | O_CLOEXEC));
  return owned(file.n, S_IFREG | 0600);
}

bool grant(const std::string &role, const std::string &project, const std::string &pin) {
  auto p = prefix(role, project);
  if (p.empty() || !is_pin(pin)) return false;
  auto dir = state_dir();
  Fd file(openat(dir.n, (p + pin).c_str(), O_CREAT | O_EXCL | O_WRONLY | O_NOFOLLOW | O_CLOEXEC, 0600));
  if (file.n < 0) return errno == EEXIST && trusted(role, project, pin);
  return owned(file.n, S_IFREG | 0600) && fsync(dir.n) == 0;
}

bool revoke(const std::string &role, const std::string &project, const std::string &pin) {
  auto p = prefix(role, project);
  if (p.empty() || !is_pin(pin)) return false;
  auto dir = state_dir();
  return unlinkat(dir.n, (p + pin).c_str(), 0) == 0 && fsync(dir.n) == 0;
}

std::vector<std::string> peers(const std::string &role, const std::string &project) {
  std::vector<std::string> pins;
  auto p = prefix(role, project);
  auto fd = state_dir();
  if (p.empty() || fd.n < 0) return pins;
  Owner<DIR, closedir> dir(fdopendir(fd.n));
  if (!dir) return pins;
  fd.n = -1;  // now owned by the directory stream
  while (auto *entry = readdir(dir.get())) {
    std::string name = std::data(entry->d_name);
    if (name.compare(0, p.size(), p) == 0 && trusted(role, project, name.substr(p.size())))
      pins.push_back(name.substr(p.size()));
  }
  std::sort(pins.begin(), pins.end());
  return pins;
}
}  // namespace tureen::pairing
