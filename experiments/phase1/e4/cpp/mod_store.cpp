// store module (opt tier): key-value store on a GKeyFile. Mirrors
// ../zig/mod_store.zig.
#include <glib.h>

#include "api.h"

namespace {
const tureen_api *A;
GKeyFile *kf = nullptr;
using tureen::CStr;

void ping(const uint8_t *, size_t, tureen_reply *r) { tureen::reply(A, r, true, "store"); }

void set(const uint8_t *arg, size_t len, tureen_reply *r) {
  std::string_view k, v;
  if (!tureen::split2(tureen::view(arg, len), k, v)) return tureen::reply(A, r, false, "invalid_args");
  CStr key(k), value(v);
  g_key_file_set_string(kf, "store", key.get(), value.get());
  tureen::reply(A, r, true, "");
}

void get(const uint8_t *arg, size_t len, tureen_reply *r) {
  CStr key(tureen::view(arg, len));
  GError *err = nullptr;
  gchar *v = g_key_file_get_string(kf, "store", key.get(), &err);
  if (!v) return tureen::reply_error(A, r, err);
  tureen::reply(A, r, true, v);
  g_free(v);
}

void del(const uint8_t *arg, size_t len, tureen_reply *r) {
  CStr key(tureen::view(arg, len));
  GError *err = nullptr;
  if (!g_key_file_remove_key(kf, "store", key.get(), &err)) return tureen::reply_error(A, r, err);
  tureen::reply(A, r, true, "");
}

void save_load(const uint8_t *arg, size_t len, tureen_reply *r, bool do_save) {
  CStr path(tureen::view(arg, len));
  GError *err = nullptr;
  gboolean ok = do_save ? g_key_file_save_to_file(kf, path.get(), &err)
                        : g_key_file_load_from_file(kf, path.get(), G_KEY_FILE_NONE, &err);
  if (!ok) return tureen::reply_error(A, r, err);
  tureen::reply(A, r, true, "");
}

void save(const uint8_t *arg, size_t len, tureen_reply *r) { save_load(arg, len, r, true); }
void load(const uint8_t *arg, size_t len, tureen_reply *r) { save_load(arg, len, r, false); }

void init(const tureen_api *a) {
  A = a;
  kf = g_key_file_new();
  a->register_op("store.ping", &ping);
  a->register_op("store.set", &set);
  a->register_op("store.get", &get);
  a->register_op("store.delete", &del);
  a->register_op("store.save", &save);
  a->register_op("store.load", &load);
}
}  // namespace

TUREEN_MODULE(store)
