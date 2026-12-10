// fs module (std tier): GLib file helpers. Mirrors ../zig/mod_fs.zig.
#include <gio/gio.h>
#include <glib/gstdio.h>

#include <string>

#include "api.h"

namespace {
const tureen_api *A;
using tureen::CStr;

void ping(const uint8_t *, size_t, tureen_reply *r) { tureen::reply(A, r, true, "fs"); }

void op_read_text_file(const uint8_t *arg, size_t len, tureen_reply *r) {
  CStr path(tureen::view(arg, len));
  gchar *data = nullptr;
  gsize n = 0;
  GError *err = nullptr;
  if (!g_file_get_contents(path.get(), &data, &n, &err)) return tureen::reply_error(A, r, err);
  A->reply(r, 1, reinterpret_cast<const uint8_t *>(data), n);
  g_free(data);
}

void op_write_text_file(const uint8_t *arg, size_t len, tureen_reply *r) {
  std::string_view p, body;
  if (!tureen::split2(tureen::view(arg, len), p, body)) return tureen::reply(A, r, false, "invalid_args");
  CStr path(p);
  GError *err = nullptr;
  if (!g_file_set_contents(path.get(), body.data(), static_cast<gssize>(body.size()), &err))
    return tureen::reply_error(A, r, err);
  tureen::reply(A, r, true, "");
}

void op_stat(const uint8_t *arg, size_t len, tureen_reply *r) {
  CStr path(tureen::view(arg, len));
  GFile *f = g_file_new_for_path(path.get());
  GError *err = nullptr;
  GFileInfo *info = g_file_query_info(f, "standard::size", G_FILE_QUERY_INFO_NONE, nullptr, &err);
  g_object_unref(f);
  if (!info) return tureen::reply_error(A, r, err);
  std::string s = std::to_string(static_cast<long long>(g_file_info_get_size(info)));
  g_object_unref(info);
  tureen::reply(A, r, true, s);
}

void op_read_dir(const uint8_t *arg, size_t len, tureen_reply *r) {
  CStr path(tureen::view(arg, len));
  GError *err = nullptr;
  GDir *d = g_dir_open(path.get(), 0, &err);
  if (!d) return tureen::reply_error(A, r, err);
  std::string s;
  while (const char *name = g_dir_read_name(d)) {
    if (!s.empty()) s += '\n';
    s += name;
  }
  g_dir_close(d);
  tureen::reply(A, r, true, s);
}

void op_remove(const uint8_t *arg, size_t len, tureen_reply *r) {
  CStr path(tureen::view(arg, len));
  tureen::reply(A, r, g_remove(path.get()) == 0, "");
}

void op_rename(const uint8_t *arg, size_t len, tureen_reply *r) {
  std::string_view a, b;
  if (!tureen::split2(tureen::view(arg, len), a, b)) return tureen::reply(A, r, false, "invalid_args");
  CStr from(a), to(b);
  tureen::reply(A, r, g_rename(from.get(), to.get()) == 0, "");
}

void op_mkdir(const uint8_t *arg, size_t len, tureen_reply *r) {
  CStr path(tureen::view(arg, len));
  tureen::reply(A, r, g_mkdir_with_parents(path.get(), 0755) == 0, "");
}

void init(const tureen_api *a) {
  A = a;
  a->register_op("fs.ping", &ping);
  a->register_op("fs.readTextFile", &op_read_text_file);
  a->register_op("fs.writeTextFile", &op_write_text_file);
  a->register_op("fs.stat", &op_stat);
  a->register_op("fs.readDir", &op_read_dir);
  a->register_op("fs.remove", &op_remove);
  a->register_op("fs.rename", &op_rename);
  a->register_op("fs.mkdir", &op_mkdir);
}
}  // namespace

TUREEN_MODULE(fs)
