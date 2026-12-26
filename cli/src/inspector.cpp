#include "inspector.h"

#include <charconv>
#include <libsoup/soup.h>

#include "session.h"

namespace tureen::cli {
namespace {
using json::Value;

void respond(SoupServerMessage *msg, unsigned status, const char *mime, const std::string &body) {
  soup_server_message_set_status(msg, status, nullptr);
  soup_server_message_set_response(msg, mime, SOUP_MEMORY_COPY, body.data(), body.size());
}
}  // namespace

Inspector::~Inspector() {
  if (server_) g_object_unref(server_);
}

std::string Inspector::open(InspectQuery query) {
  if (!server_) {
    const auto exe = self_exe();
    if (exe.empty() || exe.front() != '/') return {};
    assets_ = exe.substr(0, exe.rfind('/')) + "/inspector/";
    if (!is_file(assets_ + "index.html")) return {};
    auto *s = soup_server_new(nullptr, nullptr);
    if (!soup_server_listen_local(s, 0, SOUP_SERVER_LISTEN_IPV4_ONLY, nullptr)) {
      g_object_unref(s);
      return {};
    }
    auto *urls = soup_server_get_uris(s);
    authority_ = "127.0.0.1:" + std::to_string(g_uri_get_port(static_cast<GUri *>(urls->data)));
    g_slist_free_full(urls, [](gpointer uri) { g_uri_unref(static_cast<GUri *>(uri)); });
    bearer_ = random_hex(32);
    query_ = std::move(query);
    server_ = s;
    // No body, including on rejected requests. Do not buffer uploads.
    soup_server_add_early_handler(s, nullptr, [](SoupServer *, SoupServerMessage *m, const char *, GHashTable *, void *) {
      soup_message_body_set_accumulate(soup_server_message_get_request_body(m), false);
      auto *h = soup_server_message_get_request_headers(m);
      if (g_strcmp0(soup_server_message_get_method(m), "GET") != 0 ||
          soup_message_headers_get_one(h, "Transfer-Encoding") || soup_message_headers_get_content_length(h) > 0)
        soup_server_message_set_status(m, 405, nullptr);
    }, nullptr, nullptr);
    soup_server_add_handler(s, nullptr, [](SoupServer *server, SoupServerMessage *m, const char *path,
                                           GHashTable *params, void *data) {
      auto &self = *static_cast<Inspector *>(data);
      auto *out = soup_server_message_get_response_headers(m);
      soup_message_headers_replace(out, "Cache-Control", "no-store");
      soup_message_headers_replace(out, "Referrer-Policy", "no-referrer");
      soup_message_headers_replace(out, "X-Content-Type-Options", "nosniff");
      soup_message_headers_replace(out, "Content-Security-Policy", "default-src 'none'; script-src 'self'; "
          "style-src 'self'; connect-src 'self'; frame-ancestors 'none'; base-uri 'none'; form-action 'none'");
      auto *in = soup_server_message_get_request_headers(m);
      const char *host = soup_message_headers_get_list(in, "Host");
      const char *origin = soup_message_headers_get_list(in, "Origin");
      if (!host || self.authority_ != host || (origin && "http://" + self.authority_ != origin))
        return respond(m, 403, "text/plain", "Forbidden");
      std::string p(path);
      if (p == "/" || p == "/inspector.js" || p == "/inspector.css") {
        auto body = read_file(self.assets_ + (p == "/" ? "index.html" : p.substr(1)), 1u << 20);
        if (!body) return respond(m, 404, "text/plain", "Inspector asset not installed");
        return respond(m, 200, p == "/" ? "text/html" : p == "/inspector.js" ? "text/javascript" : "text/css", *body);
      }
      if (p.rfind("/api/", 0) != 0) return respond(m, 404, "text/plain", "Not found");
      const char *auth = soup_message_headers_get_list(in, "Authorization");
      if (!auth || "Bearer " + self.bearer_ != auth) return respond(m, 401, "text/plain", "Inspect token required");
      if (self.pending_ >= 8) return respond(m, 429, "text/plain", "Too many pending reads");
      Value args = Value::object();
      args.set("panel", Value::string(p.substr(5)));
      for (const char *k : {"window", "level", "since", "limit"}) {
        auto *v = params ? static_cast<const char *>(g_hash_table_lookup(params, k)) : nullptr;
        if (!v) continue;
        std::string_view val(v);
        if (val.size() > 128 || !json::valid_utf8(val)) return respond(m, 400, "text/plain", "Invalid filter");
        if (k == std::string_view("limit") || k == std::string_view("since")) {
          int64_t n = 0;
          const char *end = val.substr(val.size()).data();
          auto parsed = std::from_chars(v, end, n);
          if (parsed.ec != std::errc() || parsed.ptr != end)
            return respond(m, 400, "text/plain", "Invalid cursor or limit");
          args.set(k, Value::number(n));
        } else args.set(k, Value::string(v));
      }
      self.pending_++;
      g_object_ref(m);
#if SOUP_CHECK_VERSION(3, 2, 0)
      (void)server;
      soup_server_message_pause(m);
#else
      soup_server_pause_message(server, m);
#endif
      self.query_(args, [&self, m, server](bool ok, const Value &v) {
        respond(m, ok ? 200 : 400, "application/json", json::write(v));
#if SOUP_CHECK_VERSION(3, 2, 0)
        (void)server;
        soup_server_message_unpause(m);
#else
        soup_server_unpause_message(server, m);
#endif
        g_object_unref(m);
        self.pending_--;
      });
    }, this, nullptr);
  }
  return "http://" + authority_ + "/#" + bearer_;
}

void Inspector::tick() {
  if (server_)
    for (unsigned i = 0; i < 16 && g_main_context_iteration(nullptr, false); i++) {}
}
}  // namespace tureen::cli
