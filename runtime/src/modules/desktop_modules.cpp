// dialog, clipboard, shell, notification, menu, dragdrop, tray, deeplink and
// http: modules that call the platform layer (include/tureen/pal_modules.h).
#include <cstring>
#include <memory>
#include <set>

#include "std_modules.h"
#include "tureen/pal_modules.h"

namespace tureen::mod {

bool bounded_tray_png(std::string_view bytes) {
  constexpr char header[] = "\x89PNG\r\n\x1a\n\0\0\0\rIHDR";
  if (bytes.size() < 33 || bytes.size() > (1u << 20) || std::memcmp(bytes.data(), header, sizeof(header) - 1))
    return false;
  auto dimension = [&](size_t pos) {
    uint32_t n = 0;
    for (size_t i = pos; i < pos + 4; ++i) n = (n << 8) | static_cast<unsigned char>(bytes[i]);
    return n != 0 && n <= 1024;
  };
  return dimension(16) && dimension(20);
}

namespace {

// Operations that wait for the user, or that carry their own timeout, get a
// call timeout longer than the 30 s default.
constexpr OpOptions kInteractive{false, 3600000};

Result unsupported(const char *what) {
  return Result::error(code::kUnsupported, std::string(what) + " is not available on this platform");
}

Result failed(tureen_status s, const char *what) {
  if (s == TUREEN_UNSUPPORTED) return unsupported(what);
  if (s == TUREEN_INVALID_ARGUMENT) return Result::error(code::kInvalidArgument, std::string(what) + ": rejected");
  return Result::error(code::kInternal, std::string(what) + " failed");
}

std::string str_arg(const Request &r, const char *k, const char *def = "") {
  const json::Value *v = r.args.get(k);
  return v ? v->text() : std::string(def);
}

bool bool_arg(const Request &r, const char *k) {
  const json::Value *v = r.args.get(k);
  return v && v->is_bool() && v->as_bool();
}

// ---- menus: JSON items -> tureen_menu_item trees that own their strings ----

struct MenuTree {
  std::vector<std::unique_ptr<std::string>> strings;
  std::vector<std::unique_ptr<std::vector<tureen_menu_item>>> levels;
  std::vector<tureen_menu_item> *root = nullptr;
  size_t total = 0;

  const char *keep(const std::string &s) {
    strings.push_back(std::make_unique<std::string>(s));
    return strings.back()->c_str();
  }
};

bool build_menu(MenuTree &t, const json::Value &items, int depth, std::vector<tureen_menu_item> *&out,
                std::string &error, std::set<std::string> *ids) {
  if (!items.is_array()) {
    error = "items: expected an array";
    return false;
  }
  if (depth > 4) {
    error = "items: at most 4 levels";
    return false;
  }
  t.levels.push_back(std::make_unique<std::vector<tureen_menu_item>>());
  out = t.levels.back().get();
  for (const auto &it : items.items()) {
    if (++t.total > 512) {
      error = "items: at most 512 items in a menu";
      return false;
    }
    if (!it.is_object()) {
      error = "items: expected objects";
      return false;
    }
    tureen_menu_item m{};
    m.enabled = 1;
    m.checked = -1;
    std::string label;
    for (const auto &f : it.fields()) {
      const std::string &k = f.first;
      const json::Value &v = f.second;
      if (k == "label" && v.is_string() && v.text().size() <= 256) {
        label = v.text();
        m.label = t.keep(v.text());
      } else if (k == "id" && v.is_string() && !v.text().empty() && v.text().size() <= 64) {
        m.id = t.keep(v.text());
        if (ids) ids->insert(v.text());
      } else if (k == "enabled" && v.is_bool()) {
        m.enabled = v.as_bool();
      } else if (k == "checked" && v.is_bool()) {
        m.checked = v.as_bool();
      } else if (k == "accelerator" && v.is_string() && v.text().size() <= 32) {
        m.accelerator = t.keep(v.text());
      } else if (k == "items") {
        std::vector<tureen_menu_item> *sub = nullptr;
        if (!build_menu(t, v, depth + 1, sub, error, ids)) return false;
        m.items = sub->data();
        m.count = sub->size();
      } else {
        error = "items: invalid property \"" + k + "\"";
        return false;
      }
    }
    if (!m.label) {
      error = "items: every item needs a label";
      return false;
    }
    for (char c : label)
      if (static_cast<unsigned char>(c) < 0x20) {
        error = "items: control characters in a label";
        return false;
      }
    out->push_back(m);
  }
  return true;
}

// ---- base64 for http responseType "base64" ----

std::string base64(std::string_view in) {
  static const char *k = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  std::string out;
  out.reserve((in.size() + 2) / 3 * 4);
  size_t i = 0;
  for (; i + 2 < in.size(); i += 3) {
    uint32_t v = (uint8_t(in[i]) << 16) | (uint8_t(in[i + 1]) << 8) | uint8_t(in[i + 2]);
    out += k[v >> 18];
    out += k[(v >> 12) & 63];
    out += k[(v >> 6) & 63];
    out += k[v & 63];
  }
  if (i + 1 == in.size()) {
    uint32_t v = uint8_t(in[i]) << 16;
    out += k[v >> 18];
    out += k[(v >> 12) & 63];
    out += "==";
  } else if (i + 2 == in.size()) {
    uint32_t v = (uint8_t(in[i]) << 16) | (uint8_t(in[i + 1]) << 8);
    out += k[v >> 18];
    out += k[(v >> 12) & 63];
    out += k[(v >> 6) & 63];
    out += '=';
  }
  return out;
}

// Resolves a redirect Location against the request URL.
std::string join_url(const std::string &base, const std::string &loc) {
  if (loc.rfind("http://", 0) == 0 || loc.rfind("https://", 0) == 0) return loc;
  size_t scheme_end = base.find("://");
  if (scheme_end == std::string::npos) return {};
  if (loc.rfind("//", 0) == 0) return base.substr(0, scheme_end + 1) + loc;
  size_t host_end = base.find_first_of("/?#", scheme_end + 3);
  std::string origin = host_end == std::string::npos ? base : base.substr(0, host_end);
  if (!loc.empty() && loc[0] == '/') return origin + loc;
  std::string path = host_end == std::string::npos ? "/" : base.substr(host_end);
  path = path.substr(0, path.find_first_of("?#"));
  path = path.substr(0, path.rfind('/') + 1);
  return origin + (path.empty() ? "/" : path) + loc;
}

std::string_view authority(std::string_view url) {
  return url.substr(0, url.find_first_of("/?#", url.find("://") + 3));
}

// A scope matches URL text. Refuse spellings that the native handler could
// reinterpret as a different authority or a different path after the check.
bool scoped_url(const std::string &url) {
  for (unsigned char c : url)
    if (c <= 0x20 || c == 0x7f || c == '\\') return false;
  if (url.rfind("mailto:", 0) == 0) return true;
  auto origin = authority(url);
  auto host = origin.substr(origin.find("://") + 3);
  if ((host.empty() && url.rfind("file://", 0) != 0) || host.find_first_of("@%") != host.npos) return false;
  auto path = std::string_view(url).substr(origin.size());
  path = path.substr(0, path.find_first_of("?#"));
  while (!path.empty()) {
    path.remove_prefix(1);
    auto end = path.find('/');
    auto part = path.substr(0, end);
    if (part == "." || part == "..") return false;
    for (size_t i = 0; i < part.size(); ++i) {
      if (part[i] != '%') continue;
      auto digit = [](char c) {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        return -1;
      };
      if (i + 2 >= part.size()) return false;
      int hi = digit(part[i + 1]), lo = digit(part[i + 2]);
      if (hi < 0 || lo < 0) return false;
      int c = hi * 16 + lo;
      if (c < 0x20 || c == 0x7f || c == '/' || c == '\\' || c == '%' || c == '.' || c == '-' || c == '_' ||
          c == '~' || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9')) return false;
      i += 2;
    }
    if (end == path.npos) break;
    path.remove_prefix(end);
  }
  return true;
}


// ---- state shared with the PAL callbacks ----

struct Desktop {
  Runtime *rt = nullptr;
  StdContext *ctx = nullptr;
  std::set<uint64_t> drop_windows;
  std::map<uint64_t, uint64_t> notifications;  // notification id -> window id
  uint64_t tray_owner = 0;
  std::set<std::string> menu_ids;  // ids of the current window menus (not checked; for debugging)

  ~Desktop() { tureen_pal_set_module_callbacks(nullptr); }
};

json::Value id_payload(const char *id) {
  json::Value p = json::Value::object();
  p.set("id", json::Value::string(id ? id : ""));
  return p;
}

}  // namespace

void register_desktop(Runtime &rt, StdContext &ctx, Profile profile) {
  auto d = std::make_shared<Desktop>();
  d->rt = &rt;
  d->ctx = &ctx;
  tureen_pal_module_callbacks cb{};
  cb.ctx = d.get();
  cb.on_menu = [](void *c, tureen_window *w, const char *id) {
    auto *ds = static_cast<Desktop *>(c);
    if (!id || !*id) return;
    if (w) {
      if (uint64_t wid = ds->rt->window_id_of(w)) ds->rt->emit(wid, "menu.click", id_payload(id), true);
    } else if (ds->tray_owner && ds->rt->window_info(ds->tray_owner)) {
      ds->rt->emit(ds->tray_owner, "tray.menu", id_payload(id), true);
    }
  };
  cb.on_tray_click = [](void *c) {
    auto *ds = static_cast<Desktop *>(c);
    if (ds->tray_owner && ds->rt->window_info(ds->tray_owner))
      ds->rt->emit(ds->tray_owner, "tray.click", json::Value::object(), true);
  };
  cb.on_notification_click = [](void *c, uint64_t id) {
    auto *ds = static_cast<Desktop *>(c);
    auto it = ds->notifications.find(id);
    if (it == ds->notifications.end() || !ds->rt->window_info(it->second)) return;
    json::Value p = json::Value::object();
    p.set("id", json::Value::number(static_cast<int64_t>(id)));
    ds->rt->emit(it->second, "notification.click", p, true);
  };
  cb.on_drop = [](void *c, tureen_window *w, const char *const *paths, size_t count) {
    auto *ds = static_cast<Desktop *>(c);
    uint64_t wid = ds->rt->window_id_of(w);
    if (!wid || !ds->drop_windows.count(wid) ||
        !ds->rt->check_scope(wid, "dragdrop:receive", "dragdrop", "value", "").allowed) return;
    json::Value list = json::Value::array();
    int64_t denied = 0;
    for (size_t i = 0; i < count && i < 4096; i++) {
      std::string path = paths[i] ? paths[i] : "";
      auto p = ds->rt->check_scope(wid, "fs:read", "fs", "path", path).allowed ? resolve_path(path) : std::nullopt;
      if (p && ds->rt->check_scope(wid, "fs:read", "fs", "path", *p).allowed) list.push(json::Value::string(*p));
      else denied++;
    }
    json::Value payload = json::Value::object();
    payload.set("paths", std::move(list));
    payload.set("denied", json::Value::number(denied));
    ds->rt->emit(wid, "dragdrop.drop", payload, true);
  };
  tureen_pal_set_module_callbacks(&cb);
  rt.on_window_closed([d](uint64_t wid) {
    d->drop_windows.erase(wid);
    for (auto it = d->notifications.begin(); it != d->notifications.end();)
      it = it->second == wid ? d->notifications.erase(it) : std::next(it);
    if (d->tray_owner == wid) {
      tureen_pal_tray_remove();
      d->tray_owner = 0;
    }
  });

  // ---- dialog ----
  struct FilterSet {
    std::vector<std::string> names;
    std::vector<std::vector<std::string>> exts;
    std::vector<std::vector<const char *>> ptrs;
    std::vector<tureen_file_filter> filters;
    void build(const json::Value *f) {
      if (!f) return;
      for (const auto &x : f->items()) {
        names.push_back(x.get("name")->text());
        exts.emplace_back();
        for (const auto &e : x.get("extensions")->items()) exts.back().push_back(e.text());
      }
      for (size_t i = 0; i < names.size(); i++) {
        ptrs.emplace_back();
        for (const auto &e : exts[i]) ptrs.back().push_back(e.c_str());
      }
      for (size_t i = 0; i < names.size(); i++) filters.push_back({names[i].c_str(), ptrs[i].data(), ptrs[i].size()});
    }
  };
  struct FileCall {
    Runtime *rt;
    Responder resp;
    uint64_t window;
    tureen_file_dialog_mode mode;
  };
  auto file_dialog = [&rt](Request &r, tureen_file_dialog_mode mode) {
    tureen_window *w = rt.native_window(r.window_id);
    if (!w) return r.responder.respond(Result::error(code::kNotFound, "the window is gone"));
    std::string title = str_arg(r, "title"), def = str_arg(r, "defaultPath"), name = str_arg(r, "defaultName");
    FilterSet fs;
    fs.build(r.args.get("filters"));
    tureen_file_dialog dd{};
    dd.mode = mode;
    dd.multiple = mode == TUREEN_DIALOG_OPEN_FILE && bool_arg(r, "multiple");
    dd.title = title.empty() ? nullptr : title.c_str();
    dd.default_path = def.empty() ? nullptr : def.c_str();
    dd.default_name = name.empty() ? nullptr : name.c_str();
    dd.filters = fs.filters.data();
    dd.filter_count = fs.filters.size();
    auto *call = new FileCall{&rt, r.responder, r.window_id, mode};
    tureen_status s = tureen_pal_dialog_file(
        w, &dd,
        [](void *c, tureen_status st, const char *const *paths, size_t count) {
          std::unique_ptr<FileCall> fc(static_cast<FileCall *>(c));
          if (fc->resp.cancelled()) return;
          if (st != TUREEN_OK) return fc->resp.respond(failed(st, "the file dialog"));
          bool save = fc->mode == TUREEN_DIALOG_SAVE;
          bool folder = fc->mode == TUREEN_DIALOG_OPEN_FOLDER;
          json::Value list = json::Value::array();
          std::string first;
          for (size_t i = 0; i < count; i++) {
            auto p = resolve_path(paths[i] ? paths[i] : "");
            if (!p) continue;
            // The pick widens the fs scope of this window only; deny rules
            // and the missing fs permission still apply.
            fc->rt->add_session_grant(fc->window, save ? "fs:write" : "fs:read", "fs", *p, folder);
            if (first.empty()) first = *p;
            list.push(json::Value::string(*p));
          }
          if (save) return fc->resp.respond(Result::ok(json::Value::string(first)));
          fc->resp.respond(Result::ok(std::move(list)));
        },
        call);
    if (s != TUREEN_OK) {
      delete call;
      r.responder.respond(failed(s, "the file dialog"));
    }
  };
  rt.register_op("dialog.open", kInteractive, [file_dialog](Request &r) {
    file_dialog(r, bool_arg(r, "directory") ? TUREEN_DIALOG_OPEN_FOLDER : TUREEN_DIALOG_OPEN_FILE);
  });
  rt.register_op("dialog.save", kInteractive, [file_dialog](Request &r) { file_dialog(r, TUREEN_DIALOG_SAVE); });
  auto message = [&rt](Request &r, bool confirm) {
    tureen_window *w = rt.native_window(r.window_id);
    if (!w) return r.responder.respond(Result::error(code::kNotFound, "the window is gone"));
    std::string kind = str_arg(r, "kind", "info");
    tureen_message_kind k = kind == "error" ? TUREEN_MESSAGE_ERROR
                            : kind == "warning" ? TUREEN_MESSAGE_WARNING
                                                : TUREEN_MESSAGE_INFO;
    struct Call {
      Responder resp;
      bool confirm;
    };
    auto *call = new Call{r.responder, confirm};
    std::string title = str_arg(r, "title");
    tureen_status s = tureen_pal_dialog_message(
        w, title.empty() ? nullptr : title.c_str(), r.args.get("message")->text().c_str(), k, confirm,
        [](void *c, tureen_status st, int answer) {
          std::unique_ptr<Call> mc(static_cast<Call *>(c));
          if (st != TUREEN_OK) return mc->resp.respond(failed(st, "the message dialog"));
          mc->resp.respond(Result::ok(mc->confirm ? json::Value::boolean(answer != 0) : json::Value()));
        },
        call);
    if (s != TUREEN_OK) {
      delete call;
      r.responder.respond(failed(s, "the message dialog"));
    }
  };
  rt.register_op("dialog.message", kInteractive, [message](Request &r) { message(r, false); });
  rt.register_op("dialog.confirm", kInteractive, [message](Request &r) { message(r, true); });
  rt.register_op("dialog.listGrants", {}, [&rt](Request &r) {
    json::Value a = json::Value::array();
    for (const auto &g : rt.session_grants(r.window_id)) {
      if (g.scope != "fs") continue;
      json::Value o = json::Value::object();
      o.set("id", json::Value::number(static_cast<int64_t>(g.id)));
      o.set("path", json::Value::string(g.value));
      o.set("access", json::Value::string(g.permission == "fs:write" ? "write" : "read"));
      o.set("recursive", json::Value::boolean(g.tree));
      a.push(std::move(o));
    }
    r.responder.respond(Result::ok(std::move(a)));
  });
  rt.register_op("dialog.revokeGrant", {}, [&rt](Request &r) {
    uint64_t id = static_cast<uint64_t>(r.args.get("id")->as_int().value_or(0));
    r.responder.respond(Result::ok(json::Value::boolean(rt.revoke_session_grant(r.window_id, id))));
  });

  // ---- clipboard ----
  auto clip_read = [](Request &r, tureen_clip_kind kind) {
    struct Call {
      Responder resp;
      tureen_clip_kind kind;
    };
    auto *call = new Call{r.responder, kind};
    tureen_status s = tureen_pal_clipboard_read(
        kind,
        [](void *c, tureen_status st, const uint8_t *data, size_t len) {
          std::unique_ptr<Call> cc(static_cast<Call *>(c));
          if (st != TUREEN_OK) return cc->resp.respond(failed(st, "the clipboard"));
          if (cc->resp.cancelled()) return;
          if (len > (64u << 20)) return cc->resp.respond(Result::error(code::kLimit, "clipboard exceeds 64 MiB"));
          std::string bytes(reinterpret_cast<const char *>(data ? data : reinterpret_cast<const uint8_t *>("")), len);
          if (cc->kind == TUREEN_CLIP_PNG) return cc->resp.respond(Result::binary(std::move(bytes)));
          if (!valid_utf8_bytes(bytes)) bytes.clear();  // not text we can hand to JSON
          cc->resp.respond(Result::ok(json::Value::string(std::move(bytes))));
        },
        call);
    if (s != TUREEN_OK) {
      delete call;
      r.responder.respond(failed(s, "the clipboard"));
    }
  };
  rt.register_op("clipboard.readText", {}, [clip_read](Request &r) { clip_read(r, TUREEN_CLIP_TEXT); });
  rt.register_op("clipboard.readHtml", {}, [clip_read](Request &r) { clip_read(r, TUREEN_CLIP_HTML); });
  rt.register_op("clipboard.readImage", {}, [clip_read](Request &r) { clip_read(r, TUREEN_CLIP_PNG); });
  auto clip_write = [](Request &r, tureen_clip_kind kind, const std::string &data, const char *alt) {
    tureen_status s =
        tureen_pal_clipboard_write(kind, reinterpret_cast<const uint8_t *>(data.data()), data.size(), alt);
    r.responder.respond(s == TUREEN_OK ? Result::ok() : failed(s, "the clipboard"));
  };
  rt.register_op("clipboard.writeText", {}, [clip_write](Request &r) {
    clip_write(r, TUREEN_CLIP_TEXT, r.args.get("text")->text(), nullptr);
  });
  rt.register_op("clipboard.writeHtml", {}, [clip_write](Request &r) {
    std::string alt = str_arg(r, "text");
    clip_write(r, TUREEN_CLIP_HTML, r.args.get("html")->text(), alt.c_str());
  });
  rt.register_op("clipboard.writeImage", {}, [clip_write](Request &r) {
    static const char kPng[] = "\x89PNG\r\n\x1a\n";
    if (r.body.size() < 8 || std::memcmp(r.body.data(), kPng, 8) != 0)
      return r.responder.respond(Result::error(code::kInvalidArgument, "the image must be PNG bytes"));
    clip_write(r, TUREEN_CLIP_PNG, std::string(r.body), nullptr);
  });

  // ---- shell ----
  rt.register_op("shell.open", {}, [](Request &r) {
    const std::string &url = r.args.get("url")->text();
    static const char *kSchemes[] = {"http://", "https://", "mailto:", "file://"};
    bool ok = false;
    for (const char *s : kSchemes) ok = ok || url.rfind(s, 0) == 0;
    if (!ok || !scoped_url(url))
      return r.responder.respond(
          Result::error(code::kInvalidArgument, "url: only http, https, mailto and file URLs are opened"));
    tureen_status s = tureen_pal_open_uri(url.c_str());
    r.responder.respond(s == TUREEN_OK ? Result::ok() : failed(s, "opening the URL"));
  });

  // ---- notification ----
  rt.register_op("notification.permissionState", {}, [](Request &r) {
    int s = tureen_pal_notification_state();
    r.responder.respond(Result::ok(json::Value::string(s > 0 ? "granted" : s == 0 ? "denied" : "unavailable")));
  });
  rt.register_op("notification.show", {}, [d](Request &r) {
    uint64_t id = 0;
    std::string body = str_arg(r, "body");
    tureen_status s = tureen_pal_notification_show(r.args.get("title")->text().c_str(), body.c_str(), &id);
    if (s != TUREEN_OK) return r.responder.respond(failed(s, "notifications"));
    if (d->notifications.size() >= 1024) d->notifications.erase(d->notifications.begin());
    d->notifications[id] = r.window_id;
    r.responder.respond(Result::ok(json::Value::number(static_cast<int64_t>(id))));
  });

  // ---- menu ----
  rt.register_op("menu.setWindowMenu", {}, [&rt](Request &r) {
    tureen_window *w = rt.native_window(r.window_id);
    if (!w) return r.responder.respond(Result::error(code::kNotFound, "the window is gone"));
    MenuTree t;
    std::string error;
    std::vector<tureen_menu_item> *items = nullptr;
    if (!build_menu(t, *r.args.get("items"), 1, items, error, nullptr))
      return r.responder.respond(Result::error(code::kInvalidArgument, error));
    tureen_status s = tureen_pal_window_set_menu(w, items->data(), items->size());
    r.responder.respond(s == TUREEN_OK ? Result::ok() : failed(s, "window menus"));
  });
  rt.register_op("menu.popup", kInteractive, [&rt](Request &r) {
    tureen_window *w = rt.native_window(r.window_id);
    if (!w) return r.responder.respond(Result::error(code::kNotFound, "the window is gone"));
    auto t = std::make_unique<MenuTree>();
    std::string error;
    std::vector<tureen_menu_item> *items = nullptr;
    if (!build_menu(*t, *r.args.get("items"), 1, items, error, nullptr))
      return r.responder.respond(Result::error(code::kInvalidArgument, error));
    struct Call {
      Responder resp;
      std::unique_ptr<MenuTree> tree;
    };
    auto *call = new Call{r.responder, std::move(t)};
    tureen_status s = tureen_pal_window_popup_menu(
        w, items->data(), items->size(),
        [](void *c, tureen_status st, const char *id) {
          std::unique_ptr<Call> pc(static_cast<Call *>(c));
          if (st != TUREEN_OK) return pc->resp.respond(failed(st, "context menus"));
          pc->resp.respond(Result::ok(json::Value::string(id ? id : "")));
        },
        call);
    if (s != TUREEN_OK) {
      delete call;
      r.responder.respond(failed(s, "context menus"));
    }
  });

  // ---- dragdrop ----
  auto set_drop = [&rt, d](Request &r, bool on) {
    tureen_window *w = rt.native_window(r.window_id);
    if (!w) return r.responder.respond(Result::error(code::kNotFound, "the window is gone"));
    tureen_status s = tureen_pal_window_set_drop(w, on);
    if (s != TUREEN_OK) return r.responder.respond(failed(s, "file drops"));
    if (on) d->drop_windows.insert(r.window_id);
    else d->drop_windows.erase(r.window_id);
    r.responder.respond(Result::ok());
  };
  rt.register_op("dragdrop.enable", {}, [set_drop](Request &r) { set_drop(r, true); });
  rt.register_op("dragdrop.disable", {}, [set_drop](Request &r) { set_drop(r, false); });

  if (profile != Profile::Full) return;

  // ---- tray ----
  rt.register_op("tray.set", {}, [d](Request &r) {
    if (r.body.size() > (1u << 20))
      return r.responder.respond(Result::error(code::kLimit, "the icon is larger than 1 MiB"));
    if (!r.body.empty() && !bounded_tray_png(r.body))
      return r.responder.respond(Result::error(code::kInvalidArgument, "expected a PNG icon up to 1024 by 1024"));
    MenuTree t;
    std::string error;
    std::vector<tureen_menu_item> *items = nullptr;
    json::Value none = json::Value::array();
    const json::Value *it = r.args.get("items");
    if (!build_menu(t, it ? *it : none, 1, items, error, nullptr))
      return r.responder.respond(Result::error(code::kInvalidArgument, error));
    std::string tooltip = str_arg(r, "tooltip");
    tureen_status s = tureen_pal_tray_set(tooltip.c_str(),
                                          r.body.empty() ? nullptr : reinterpret_cast<const uint8_t *>(r.body.data()),
                                          r.body.size(), items->data(), items->size());
    if (s != TUREEN_OK) return r.responder.respond(failed(s, "the tray"));
    d->tray_owner = r.window_id;
    r.responder.respond(Result::ok());
  });
  rt.register_op("tray.remove", {}, [d](Request &r) {
    tureen_status s = tureen_pal_tray_remove();
    if (s != TUREEN_OK) return r.responder.respond(failed(s, "the tray"));
    d->tray_owner = 0;
    r.responder.respond(Result::ok());
  });

  // ---- deeplink ----
  rt.register_op("deeplink.getCurrent", {}, [&ctx](Request &r) {
    json::Value a = json::Value::array();
    for (const auto &u : ctx.deeplinks) a.push(json::Value::string(u));
    r.responder.respond(Result::ok(std::move(a)));
  });
}

// ---- http ----

void register_http(Runtime &rt, StdContext &) {
  rt.register_op("http.fetch", OpOptions{false, 610000}, [&rt](Request &r) {
    static const std::set<std::string> kForbidden = {"host", "content-length", "transfer-encoding", "connection",
                                                     "upgrade", "te", "trailer", "keep-alive", "proxy-authorization"};
    std::string headers;
    if (const json::Value *h = r.args.get("headers")) {
      if (!h->is_object() || h->fields().size() > 64)
        return r.responder.respond(Result::error(code::kInvalidArgument, "params.headers: expected an object of up to 64 strings"));
      for (const auto &kv : h->fields()) {
        std::string lower;
        for (char c : kv.first) lower += static_cast<char>(c >= 'A' && c <= 'Z' ? c + 32 : c);
        bool name_ok = !kv.first.empty() && kv.first.size() <= 256;
        for (char c : kv.first)
          name_ok = name_ok && c > 0x20 && c < 0x7f && c != ':';
        bool value_ok = kv.second.is_string() && kv.second.text().size() <= 8192;
        for (char c : value_ok ? kv.second.text() : std::string())
          value_ok = value_ok && c != '\r' && c != '\n' && c != '\0';
        if (!name_ok || !value_ok || kForbidden.count(lower))
          return r.responder.respond(Result::error(code::kInvalidArgument, "params.headers." + kv.first + ": not allowed"));
        headers += kv.first + ": " + kv.second.text() + "\n";
      }
    }
    struct Call {
      Runtime *rt;
      Responder resp;
      uint64_t window;
      std::string method, url, headers, body;
      bool base64 = false;
      uint32_t timeout_ms = 30000;
      int64_t started_ms = tureen_pal_now_ns() / 1000000;
      size_t max_bytes = 16u << 20;
      int redirects_left = 5;
      uint64_t handle = 0;
    };
    auto call = std::make_shared<Call>();
    call->rt = &rt;
    call->resp = r.responder;
    call->window = r.window_id;
    call->method = str_arg(r, "method", "GET");
    call->url = r.args.get("url")->text();
    call->headers = headers;
    call->body = str_arg(r, "body");
    call->base64 = str_arg(r, "responseType") == "base64";
    if (const json::Value *t = r.args.get("timeoutMs")) call->timeout_ms = static_cast<uint32_t>(*t->as_int());
    if (const json::Value *m = r.args.get("maxBytes")) call->max_bytes = static_cast<size_t>(*m->as_int());
    if (const json::Value *m = r.args.get("maxRedirects")) call->redirects_left = static_cast<int>(*m->as_int());
    if ((call->url.rfind("http://", 0) != 0 && call->url.rfind("https://", 0) != 0) || !scoped_url(call->url))
      return r.responder.respond(Result::error(code::kInvalidArgument, "url: only http and https"));

    // One request; redirects start the next one after a scope check.
    struct Step {
      static void go(std::shared_ptr<Call> c) {
        tureen_http_request req{};
        req.method = c->method.c_str();
        req.url = c->url.c_str();
        req.headers = c->headers.empty() ? nullptr : c->headers.c_str();
        req.body = reinterpret_cast<const uint8_t *>(c->body.data());
        req.body_len = c->body.size();
        int64_t left = c->timeout_ms - (tureen_pal_now_ns() / 1000000 - c->started_ms);
        if (left <= 0) return c->resp.respond(Result::error(code::kTimeout, "timed out"));
        req.timeout_ms = static_cast<uint32_t>(left);
        req.max_bytes = c->max_bytes;
        auto *holder = new std::shared_ptr<Call>(c);
        c->handle = tureen_pal_http_request(&req, &Step::done, holder);
        if (!c->handle) {
          delete holder;
          c->resp.respond(unsupported("http"));
        } else c->resp.on_cancel([handle = c->handle] { tureen_pal_http_cancel(handle); });
      }
      static void done(void *ctx, tureen_status st, int status, const char *hdrs, const uint8_t *body, size_t len,
                       const char *error) {
        std::unique_ptr<std::shared_ptr<Call>> holder(static_cast<std::shared_ptr<Call> *>(ctx));
        std::shared_ptr<Call> c = *holder;
        if (c->resp.cancelled()) return c->resp.respond(Result::error(code::kCancelled, "cancelled"));
        if (st != TUREEN_OK) {
          if (st == TUREEN_UNSUPPORTED) return c->resp.respond(unsupported("http"));
          std::string e = error ? error : "request failed";
          const char *cd = e.find("timed out") != std::string::npos ? code::kTimeout
                           : e.find("larger") != std::string::npos ? code::kLimit
                                                                    : code::kNetwork;
          return c->resp.respond(Result::error(cd, cd == code::kTimeout ? "timed out" :
                                                   cd == code::kLimit ? "response exceeds maxBytes" : "HTTP request failed"));
        }
        json::Value h = json::Value::object();
        std::map<std::string, std::string> merged;
        std::string location;
        std::string all = hdrs ? hdrs : "";
        for (size_t pos = 0; pos < all.size();) {
          size_t end = all.find('\n', pos);
          if (end == std::string::npos) end = all.size();
          std::string line = all.substr(pos, end - pos);
          pos = end + 1;
          size_t colon = line.find(':');
          if (colon == std::string::npos) continue;
          std::string name = line.substr(0, colon), value = line.substr(colon + 1);
          while (!value.empty() && value[0] == ' ') value.erase(0, 1);
          for (char &ch : name) ch = static_cast<char>(ch >= 'A' && ch <= 'Z' ? ch + 32 : ch);
          std::string &slot = merged[name];
          slot = slot.empty() ? value : slot + ", " + value;
          if (name == "location") location = value;
        }
        bool redirect = status == 301 || status == 302 || status == 303 || status == 307 || status == 308;
        if (redirect && !location.empty()) {
          if (c->redirects_left-- <= 0)
            return c->resp.respond(Result::error(code::kNetwork, "too many redirects"));
          std::string next = join_url(c->url, location);
          if ((next.rfind("http://", 0) != 0 && next.rfind("https://", 0) != 0) || !scoped_url(next))
            return c->resp.respond(Result::error(code::kNetwork, "redirect to a non-http URL"));
          policy::Decision dec = c->rt->check_scope(c->window, "http:fetch", "http", "url", next);
          if (!dec.allowed) return c->resp.respond(c->rt->denied(dec));
          // Custom headers can contain credentials under arbitrary names.
          if (authority(next) != authority(c->url)) c->headers.clear();
          if (status == 303 || ((status == 301 || status == 302) && c->method == "POST")) {
            c->method = "GET";
            c->body.clear();
          }
          c->url = next;
          return go(c);
        }
        for (const auto &kv : merged) h.set(kv.first, json::Value::string(kv.second));
        std::string data(reinterpret_cast<const char *>(body ? body : reinterpret_cast<const uint8_t *>("")), len);
        if (!c->base64 && !valid_utf8_bytes(data))
          return c->resp.respond(Result::error(code::kInvalidArgument, "the response is not UTF-8 text; use responseType \"base64\""));
        json::Value o = json::Value::object();
        o.set("status", json::Value::number(status));
        o.set("url", json::Value::string(c->url));
        o.set("headers", std::move(h));
        o.set("body", json::Value::string(c->base64 ? base64(data) : std::move(data)));
        c->resp.respond(Result::ok(std::move(o)));
      }
    };
    Step::go(call);
  });
}

}  // namespace tureen::mod
