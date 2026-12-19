// dialog, clipboard, shell, notification, menu, dragdrop, tray, deeplink and
// http: modules that call the platform layer (include/tureen/pal_modules.h).
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <set>
#include <string_view>

#include "../safety/checked.h"
#include "../safety/callback_context.h"
#include "std_modules.h"
#include "tureen/pal_modules.h"

namespace tureen::mod {

using namespace std::string_view_literals;

bool bounded_tray_png(std::string_view bytes) {
  constexpr std::string_view header = "\x89PNG\r\n\x1a\n\0\0\0\rIHDR"sv;
  if (bytes.size() < 33 || bytes.size() > (1u << 20) || bytes.substr(0, header.size()) != header) return false;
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

// ---- the C ABI of the PAL ----

// Bytes that the PAL passes as a pointer and a length. nullopt for a null
// pointer with a nonzero length.
std::optional<std::string_view> abi_bytes(const uint8_t *p, size_t n) {
  if (n == 0) return std::string_view();
  if (p == nullptr) return std::nullopt;
  // SAFETY: the PAL contract (include/tureen/pal_modules.h) is that p points
  // to n valid bytes for the duration of the callback that passes them; the
  // view does not outlive that callback. char may alias any object.
  TUREEN_UNSAFE_BEGIN("pointer and length from the PAL C ABI");
  return std::string_view(reinterpret_cast<const char *>(p), n);
  TUREEN_UNSAFE_END();
}

// Elements that the PAL passes as a pointer and a count. nullopt for a null
// pointer with a nonzero count.
template <class T>
std::optional<safety::Span<T>> abi_span(T *p, size_t n) {
  if (n == 0) return safety::Span<T>();
  if (p == nullptr) return std::nullopt;
  // SAFETY: the PAL contract (include/tureen/pal_modules.h) is that p points
  // to n valid elements for the duration of the callback that passes them;
  // the span does not outlive that callback.
  TUREEN_UNSAFE_BEGIN("pointer and count from the PAL C ABI");
  return safety::Span<T>::from_raw(p, n);
  TUREEN_UNSAFE_END();
}

// The bytes of s in the form the PAL takes them. char and uint8_t have the
// same size and representation.
const uint8_t *abi_data(std::string_view s) { return reinterpret_cast<const uint8_t *>(s.data()); }

using safety::callback::forget;
using safety::callback::park;
using safety::callback::peek;
using safety::callback::unpark;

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

// ---- menus: JSON items -> a model that can be mutated, then to PAL trees ----

const std::set<std::string> &menu_roles() {
  static const std::set<std::string> roles = {
      "about", "services", "hide", "hideOthers", "showAll", "quit", "close", "minimize",
      "zoom",  "fullscreen", "undo", "redo",    "cut",     "copy", "paste", "selectAll",
      "app",
  };
  return roles;
}

// One parsed menu item. The window menu keeps this per window so that
// menu.setItem and menu.setSubmenuItems can change it and rebuild through the
// PAL without losing the rest of the tree.
struct MenuNode {
  std::string id, label, accelerator, role;
  bool enabled = true;
  int checked = -1;  // -1: not a check item; 0 or 1: check item
  bool submenu = false;  // the item had an `items` array (possibly empty)
  std::vector<MenuNode> items;
};

// `top_level` is true only for the items of the window menu bar: the `app`
// role belongs there. `total` and `ids` are shared by the whole tree.
bool parse_menu(const json::Value &items, int depth, bool top_level, std::vector<MenuNode> &out, size_t &total,
                std::set<std::string> *ids, std::string &error) {
  if (!items.is_array()) {
    error = "items: expected an array";
    return false;
  }
  if (depth > 4) {
    error = "items: at most 4 levels";
    return false;
  }
  int app_menus = 0;
  for (const auto &it : items.items()) {
    if (++total > 512) {
      error = "items: at most 512 items in a menu";
      return false;
    }
    if (!it.is_object()) {
      error = "items: expected objects";
      return false;
    }
    MenuNode m;
    bool checked_given = false;
    for (const auto &f : it.fields()) {
      const std::string &k = f.first;
      const json::Value &v = f.second;
      if (k == "label" && v.is_string() && v.text().size() <= 256) {
        m.label = v.text();
      } else if (k == "id" && v.is_string() && !v.text().empty() && v.text().size() <= 64) {
        m.id = v.text();
        if (ids && !ids->insert(m.id).second) {
          error = "items: duplicate id \"" + m.id + "\"";
          return false;
        }
      } else if (k == "enabled" && v.is_bool()) {
        m.enabled = v.as_bool();
      } else if (k == "checked" && v.is_bool()) {
        m.checked = v.as_bool();
        checked_given = true;
      } else if (k == "accelerator" && v.is_string() && v.text().size() <= 32) {
        m.accelerator = v.text();
      } else if (k == "role" && v.is_string() && v.text().size() <= 32) {
        m.role = v.text();
      } else if (k == "items") {
        if (!parse_menu(v, depth + 1, false, m.items, total, ids, error)) return false;
        m.submenu = true;
      } else {
        error = "items: invalid property \"" + k + "\"";
        return false;
      }
    }
    if (m.label.empty()) {
      error = "items: every item needs a label";
      return false;
    }
    for (char c : m.label)
      if (static_cast<unsigned char>(c) < 0x20) {
        error = "items: control characters in a label";
        return false;
      }
    if (m.label == "-") {
      if (!m.id.empty() || !m.role.empty() || m.submenu || checked_given || !m.accelerator.empty()) {
        error = "items: a separator cannot have an id, role, items, checked or accelerator";
        return false;
      }
      out.push_back(std::move(m));
      continue;
    }
    if (!m.role.empty()) {
      if (!menu_roles().count(m.role)) {
        error = "items: unknown role \"" + m.role + "\"";
        return false;
      }
      if (!m.id.empty()) {
        error = "items: a role item cannot have an id";
        return false;
      }
      if (!m.accelerator.empty()) {
        error = "items: a role item cannot have an accelerator";
        return false;
      }
      if (checked_given) {
        error = "items: a role item cannot be a check item";
        return false;
      }
      if (m.role == "app") {
        if (!top_level || depth != 1) {
          error = "items: the app role is only valid as a top-level window menu item";
          return false;
        }
        if (++app_menus > 1) {
          error = "items: at most one app role item";
          return false;
        }
        m.submenu = true;  // an app menu without custom items is still a menu
      } else if (m.submenu) {
        error = "items: a role item cannot have items";
        return false;
      }
    }
    out.push_back(std::move(m));
  }
  return true;
}

struct MenuTree {
  std::vector<std::unique_ptr<std::string>> strings;
  std::vector<std::unique_ptr<std::vector<tureen_menu_item>>> levels;

  const char *keep(const std::string &s) {
    strings.push_back(std::make_unique<std::string>(s));
    return strings.back()->c_str();
  }
};

void emit_menu(MenuTree &t, const std::vector<MenuNode> &nodes, std::vector<tureen_menu_item> *&out) {
  static const tureen_menu_item kEmptySubmenu{};
  t.levels.push_back(std::make_unique<std::vector<tureen_menu_item>>());
  out = t.levels.back().get();
  for (const MenuNode &n : nodes) {
    tureen_menu_item m{};
    m.label = t.keep(n.label);
    if (!n.id.empty()) m.id = t.keep(n.id);
    if (!n.accelerator.empty()) m.accelerator = t.keep(n.accelerator);
    if (!n.role.empty()) m.role = t.keep(n.role);
    m.enabled = n.enabled ? 1 : 0;
    m.checked = n.checked;
    if (n.submenu) {
      std::vector<tureen_menu_item> *sub = nullptr;
      emit_menu(t, n.items, sub);
      m.items = sub->empty() ? &kEmptySubmenu : sub->data();
      m.count = sub->size();
    }
    out->push_back(m);
  }
}

// Builds one PAL tree from JSON (popups and tray menus, which are not kept).
bool build_menu(MenuTree &t, const json::Value &items, std::vector<tureen_menu_item> *&out, std::string &error) {
  std::vector<MenuNode> nodes;
  size_t total = 0;
  std::set<std::string> ids;
  if (!parse_menu(items, 1, false, nodes, total, &ids, error)) return false;
  emit_menu(t, nodes, out);
  return true;
}

MenuNode *find_menu_node(std::vector<MenuNode> &nodes, const std::string &id, int *depth = nullptr, int here = 1) {
  for (MenuNode &n : nodes) {
    if (n.id == id) {
      if (depth) *depth = here;
      return &n;
    }
    if (MenuNode *found = find_menu_node(n.items, id, depth, here + 1)) return found;
  }
  return nullptr;
}

size_t count_menu_nodes(const std::vector<MenuNode> &nodes) {
  size_t n = nodes.size();
  for (const MenuNode &x : nodes) n += count_menu_nodes(x.items);
  return n;
}

void collect_menu_ids(const std::vector<MenuNode> &nodes, const MenuNode *skip, std::set<std::string> &ids) {
  for (const MenuNode &n : nodes) {
    if (&n == skip) continue;
    if (!n.id.empty()) ids.insert(n.id);
    collect_menu_ids(n.items, skip, ids);
  }
}

// ---- base64 for http responseType "base64" ----

std::string base64(std::string_view in) {
  constexpr std::string_view k = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  std::string out;
  const size_t groups = in.size() / 3 + (in.size() % 3 != 0);
  if (groups <= out.max_size() / 4) out.reserve(groups * 4);
  size_t i = 0;
  for (; in.size() - i >= 3; i += 3) {
    uint32_t v = (uint8_t(in[i]) << 16) | (uint8_t(in[i + 1]) << 8) | uint8_t(in[i + 2]);
    out += k[v >> 18];
    out += k[(v >> 12) & 63];
    out += k[(v >> 6) & 63];
    out += k[v & 63];
  }
  if (in.size() - i == 1) {
    uint32_t v = uint8_t(in[i]) << 16;
    out += k[v >> 18];
    out += k[(v >> 12) & 63];
    out += "==";
  } else if (in.size() - i == 2) {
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
  // The runtime owns the handlers that keep this object alive, so rt
  // outlives it; ~Desktop unregisters the PAL callbacks that use it.
  Runtime *rt = nullptr;
  StdContext *ctx = nullptr;
  std::set<uint64_t> drop_windows;
  std::map<uint64_t, std::string> drop_grants;  // window -> none|session|persistent
  std::map<uint64_t, std::pair<int, int>> drag_at;  // last known drag position
  std::map<uint64_t, uint64_t> notifications;  // notification id -> window id
  uint64_t tray_owner = 0;
  std::map<uint64_t, std::vector<MenuNode>> menus;  // window -> parsed menu bar
  // The context of the PAL module callbacks.
  safety::Handle<std::weak_ptr<Desktop>> self;

  ~Desktop() {
    tureen_pal_set_module_callbacks(nullptr);
    forget(self);
  }
};

// The Desktop a module callback belongs to, or null once it is gone.
std::shared_ptr<Desktop> desktop_of(void *ctx) {
  std::optional<std::weak_ptr<Desktop>> d = peek<std::weak_ptr<Desktop>>(ctx);
  return d ? d->lock() : nullptr;
}

json::Value id_payload(const char *id) {
  json::Value p = json::Value::object();
  p.set("id", json::Value::string(id ? id : ""));
  return p;
}

// The persisted store keeps portable paths; the API reports the platform's
// form, like dialog results and drag/drop events, so both grant kinds agree.
std::string native_path(const std::string &path) {
#if defined(_WIN32)
  return std::filesystem::u8path(path).make_preferred().u8string();
#else
  return path;
#endif
}

// Drag phases and drops share one gate: the platform enabled drops for the
// window and the window may receive dragdrop events.
bool drag_allowed(Desktop *ds, uint64_t wid) {
  return wid != 0 && ds->drop_windows.count(wid) != 0 &&
         ds->rt->check_scope(wid, "dragdrop:receive", "dragdrop", "value", "").allowed;
}

// The paths of a drag the page may see: canonical and inside its fs:read
// scope. Enter and over never add a grant; only a drop is consent.
json::Value drag_paths(Desktop *ds, uint64_t wid, const char *const *paths, size_t count) {
  json::Value list = json::Value::array();
  auto entries = abi_span(paths, count);
  if (!entries) return list;
  for (size_t i = 0; i < entries->size() && i < 4096; i++) {
    const char *entry = safety::at(*entries, i);
    auto p = resolve_path(entry ? entry : "");
    if (!p) continue;
    if (ds->rt->check_scope(wid, "fs:read", "fs", "path", *p).allowed) list.push(json::Value::string(*p));
  }
  return list;
}

void put_position(const std::pair<int, int> &at, json::Value &payload) {
  json::Value pos = json::Value::object();
  pos.set("x", json::Value::number(at.first));
  pos.set("y", json::Value::number(at.second));
  payload.set("position", std::move(pos));
}

}  // namespace

void register_desktop(Runtime &rt, StdContext &ctx, Profile profile) {
  auto d = std::make_shared<Desktop>();
  d->rt = &rt;
  d->ctx = &ctx;
  // Persisted grants (ADR 0013) are app-global and live in the same private
  // directory as the program overrides. Load before any window exists.
  rt.configure_grant_store(ctx.dirs.app_data, ctx.app.id,
                           [&ctx](const char *level, const std::string &message) { app_log(ctx, level, message); });
  d->self = park(std::weak_ptr<Desktop>(d));
  tureen_pal_module_callbacks cb{};
  cb.ctx = d->self.valid() ? d->self.to_context() : nullptr;
  cb.on_menu = [](void *c, tureen_window *w, const char *id) {
    std::shared_ptr<Desktop> ds = desktop_of(c);
    if (!ds || !id || !*id) return;
    if (w) {
      if (uint64_t wid = ds->rt->window_id_of(w)) ds->rt->emit(wid, "menu.click", id_payload(id), true);
    } else if (ds->tray_owner && ds->rt->window_info(ds->tray_owner)) {
      ds->rt->emit(ds->tray_owner, "tray.menu", id_payload(id), true);
    }
  };
  cb.on_tray_click = [](void *c) {
    std::shared_ptr<Desktop> ds = desktop_of(c);
    if (ds && ds->tray_owner && ds->rt->window_info(ds->tray_owner))
      ds->rt->emit(ds->tray_owner, "tray.click", json::Value::object(), true);
  };
  cb.on_notification_click = [](void *c, uint64_t id) {
    std::shared_ptr<Desktop> ds = desktop_of(c);
    if (!ds) return;
    auto it = ds->notifications.find(id);
    if (it == ds->notifications.end() || !ds->rt->window_info(it->second)) return;
    json::Value p = json::Value::object();
    p.set("id", json::Value::number(static_cast<int64_t>(id)));
    ds->rt->emit(it->second, "notification.click", p, true);
  };
  cb.on_drop = [](void *c, tureen_window *w, const char *const *paths, size_t count) {
    std::shared_ptr<Desktop> ds = desktop_of(c);
    if (!ds) return;
    std::optional<safety::Span<const char *const>> dropped = abi_span(paths, count);
    uint64_t wid = ds->rt->window_id_of(w);
    if (!dropped || !drag_allowed(ds.get(), wid)) return;
    std::string grant = ds->drop_grants.count(wid) ? ds->drop_grants[wid] : "none";
    auto add_grant = [&](const std::string &path, bool folder) {
      if (grant == "session") {
        ds->rt->add_session_grant(wid, "fs:read", "fs", path, folder);
        return;
      }
      if (grant == "persistent" && ds->rt->add_persisted_grant(wid, "fs:read", path, folder)) return;
      // A dynamic window or an unavailable store falls back to a session grant.
      ds->rt->add_session_grant(wid, "fs:read", "fs", path, folder);
    };
    json::Value list = json::Value::array();
    int64_t denied = 0;
    for (size_t i = 0; i < dropped->size() && i < 4096; i++) {
      // A dropped path is resolved first: the grant, the scope check and the
      // event all name the canonical path. A path without an allow rule can
      // become a user grant; deny rules, a missing fs:read permission, a
      // reserved path and an invalid path stay withheld and are never granted.
      const char *entry = safety::at(*dropped, i);
      auto p = resolve_path(entry ? entry : "");
      if (!p) {
        denied++;
        continue;
      }
      std::error_code ec;
      bool folder = std::filesystem::is_directory(std::filesystem::u8path(*p), ec) && !ec;
      policy::Decision decision = ds->rt->check_scope(wid, "fs:read", "fs", "path", *p);
      bool deliver = decision.allowed;
      if (grant != "none" && (deliver || decision.reason == policy::reason::kScopeNotAllowed)) {
        // The user drop is consent: with a grant mode, add the grant before
        // the event names the path, then require fs:read again.
        add_grant(*p, folder);
        deliver = ds->rt->check_scope(wid, "fs:read", "fs", "path", *p).allowed;
      }
      if (deliver) list.push(json::Value::string(*p));
      else denied++;
    }
    json::Value payload = json::Value::object();
    payload.set("paths", std::move(list));
    payload.set("denied", json::Value::number(denied));
    auto at = ds->drag_at.find(wid);
    if (at != ds->drag_at.end()) put_position(at->second, payload);
    ds->drag_at.erase(wid);
    ds->rt->emit(wid, "dragdrop.drop", payload, true);
  };
  cb.on_drag_enter = [](void *c, tureen_window *w, const char *const *paths, size_t count, int has_position, int x,
                        int y) {
    auto ds = desktop_of(c);
    if (!ds) return;
    uint64_t wid = ds->rt->window_id_of(w);
    if (!drag_allowed(ds.get(), wid)) return;
    if (has_position) ds->drag_at[wid] = {x, y};
    json::Value payload = json::Value::object();
    payload.set("paths", drag_paths(ds.get(), wid, paths, count));
    if (has_position) put_position({x, y}, payload);
    ds->rt->emit(wid, "dragdrop.enter", payload, true);
  };
  cb.on_drag_over = [](void *c, tureen_window *w, const char *const *paths, size_t count, int has_position, int x,
                       int y) {
    auto ds = desktop_of(c);
    if (!ds) return;
    uint64_t wid = ds->rt->window_id_of(w);
    if (!drag_allowed(ds.get(), wid)) return;
    if (has_position) ds->drag_at[wid] = {x, y};
    json::Value payload = json::Value::object();
    payload.set("paths", drag_paths(ds.get(), wid, paths, count));
    if (has_position) put_position({x, y}, payload);
    ds->rt->emit(wid, "dragdrop.over", payload, true);
  };
  cb.on_drag_leave = [](void *c, tureen_window *w, const char *const *paths, size_t count, int has_position, int x,
                        int y) {
    auto ds = desktop_of(c);
    if (!ds) return;
    uint64_t wid = ds->rt->window_id_of(w);
    if (!drag_allowed(ds.get(), wid)) return;
    json::Value payload = json::Value::object();
    payload.set("paths", drag_paths(ds.get(), wid, paths, count));
    // Leave carries the last known position when the platform reports none.
    if (has_position) put_position({x, y}, payload);
    else if (ds->drag_at.count(wid)) put_position(ds->drag_at[wid], payload);
    ds->drag_at.erase(wid);
    ds->rt->emit(wid, "dragdrop.leave", payload, true);
  };
  tureen_pal_set_module_callbacks(&cb);
  rt.on_window_closed([d](uint64_t wid) {
    d->menus.erase(wid);
    d->drop_windows.erase(wid);
    d->drop_grants.erase(wid);
    d->drag_at.erase(wid);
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
    // Used only after resp.cancelled() is false, which also means that the
    // runtime still exists (callbacks run on the main thread, like ~Runtime).
    Runtime *rt;
    Responder resp;
    uint64_t window;
    tureen_file_dialog_mode mode;
    bool persist = false;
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
    safety::Handle<FileCall> call = park(FileCall{&rt, r.responder, r.window_id, mode, bool_arg(r, "persist")});
    if (!call.valid()) return r.responder.respond(failed(TUREEN_ERROR, "the file dialog"));
    tureen_status s = tureen_pal_dialog_file(
        w, &dd,
        [](void *c, tureen_status st, const char *const *paths, size_t count) {
          std::optional<FileCall> fc = unpark<FileCall>(c);
          if (!fc || fc->resp.cancelled()) return;
          if (st != TUREEN_OK) return fc->resp.respond(failed(st, "the file dialog"));
          std::optional<safety::Span<const char *const>> picked = abi_span(paths, count);
          if (!picked) return fc->resp.respond(failed(TUREEN_ERROR, "the file dialog"));
          bool save = fc->mode == TUREEN_DIALOG_SAVE;
          bool folder = fc->mode == TUREEN_DIALOG_OPEN_FOLDER;
          json::Value list = json::Value::array();
          std::string first;
          for (size_t i = 0; i < picked->size(); i++) {
            const char *entry = safety::at(*picked, i);
            auto p = resolve_path(entry ? entry : "");
            if (!p) continue;
            // The pick widens the fs scope of this window only; deny rules
            // and the missing fs permission still apply. A save pick grants
            // read and write: the app must be able to read back the file it
            // just chose. With persist, the grant is stored for the next run;
            // a window that cannot own a persisted grant gets a session grant
            // instead. A repeated pick does not duplicate an existing grant.
            auto has_session = [&](const char *permission) {
              for (const auto &g : fc->rt->session_grants(fc->window))
                if (g.scope == "fs" && g.permission == permission && g.value == *p && g.tree == folder) return true;
              return false;
            };
            auto grant = [&](const char *permission) {
              if (fc->persist && fc->rt->add_persisted_grant(fc->window, permission, *p, folder)) return;
              if (has_session(permission)) return;
              fc->rt->add_session_grant(fc->window, permission, "fs", *p, folder);
            };
            if (save) {
              grant("fs:write");
              grant("fs:read");
            } else {
              grant("fs:read");
            }
            if (first.empty()) first = *p;
            list.push(json::Value::string(*p));
          }
          if (save) return fc->resp.respond(Result::ok(json::Value::string(first)));
          fc->resp.respond(Result::ok(std::move(list)));
        },
        call.to_context());
    if (s != TUREEN_OK) {
      forget(call);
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
    safety::Handle<Call> call = park(Call{r.responder, confirm});
    if (!call.valid()) return r.responder.respond(failed(TUREEN_ERROR, "the message dialog"));
    std::string title = str_arg(r, "title");
    tureen_status s = tureen_pal_dialog_message(
        w, title.empty() ? nullptr : title.c_str(), r.args.get("message")->text().c_str(), k, confirm,
        [](void *c, tureen_status st, int answer) {
          std::optional<Call> mc = unpark<Call>(c);
          if (!mc) return;
          if (st != TUREEN_OK) return mc->resp.respond(failed(st, "the message dialog"));
          mc->resp.respond(Result::ok(mc->confirm ? json::Value::boolean(answer != 0) : json::Value()));
        },
        call.to_context());
    if (s != TUREEN_OK) {
      forget(call);
      r.responder.respond(failed(s, "the message dialog"));
    }
  };
  rt.register_op("dialog.message", kInteractive, [message](Request &r) { message(r, false); });
  rt.register_op("dialog.confirm", kInteractive, [message](Request &r) { message(r, true); });
  rt.register_op("dialog.listGrants", {}, [&rt](Request &r) {
    json::Value a = json::Value::array();
    auto add = [&a](uint64_t id, const std::string &path, const std::string &access, bool tree, bool persisted,
                    int64_t added_at) {
      json::Value o = json::Value::object();
      o.set("id", json::Value::number(static_cast<int64_t>(id)));
      o.set("path", json::Value::string(path));
      o.set("access", json::Value::string(access));
      o.set("recursive", json::Value::boolean(tree));
      o.set("persisted", json::Value::boolean(persisted));
      o.set("addedAt", json::Value::number(added_at));
      a.push(std::move(o));
    };
    for (const auto &g : rt.session_grants(r.window_id)) {
      if (g.scope != "fs") continue;
      add(g.id, native_path(g.value), g.permission == "fs:write" ? "write" : "read", g.tree, false, g.added_at);
    }
    for (const auto &g : rt.persisted_grants(r.window_id)) {
      if (g.scope != "fs") continue;
      add(g.id, native_path(g.value), g.permission == "fs:write" ? "write" : "read", g.tree, true, g.added_at);
    }
    r.responder.respond(Result::ok(std::move(a)));
  });
  rt.register_op("dialog.revokeGrant", {}, [&rt](Request &r) {
    uint64_t id = static_cast<uint64_t>(r.args.get("id")->as_int().value_or(0));
    GrantRevocation rev = rt.revoke_grant(r.window_id, id);
    if (rev.found && !rev.saved) return r.responder.respond(io_error("the grant store", rev.error));
    r.responder.respond(Result::ok(json::Value::boolean(rev.found)));
  });

  // ---- clipboard ----
  auto clip_read = [](Request &r, tureen_clip_kind kind) {
    struct Call {
      Responder resp;
      tureen_clip_kind kind;
    };
    safety::Handle<Call> call = park(Call{r.responder, kind});
    if (!call.valid()) return r.responder.respond(failed(TUREEN_ERROR, "the clipboard"));
    tureen_status s = tureen_pal_clipboard_read(
        kind,
        [](void *c, tureen_status st, const uint8_t *data, size_t len) {
          std::optional<Call> cc = unpark<Call>(c);
          if (!cc) return;
          if (st != TUREEN_OK) return cc->resp.respond(failed(st, "the clipboard"));
          if (cc->resp.cancelled()) return;
          if (len > (64u << 20)) return cc->resp.respond(Result::error(code::kLimit, "clipboard exceeds 64 MiB"));
          std::optional<std::string_view> view = abi_bytes(data, len);
          if (!view) return cc->resp.respond(failed(TUREEN_ERROR, "the clipboard"));
          std::string bytes(*view);
          if (cc->kind == TUREEN_CLIP_PNG) return cc->resp.respond(Result::binary(std::move(bytes)));
          if (!valid_utf8_bytes(bytes)) bytes.clear();  // not text we can hand to JSON
          cc->resp.respond(Result::ok(json::Value::string(std::move(bytes))));
        },
        call.to_context());
    if (s != TUREEN_OK) {
      forget(call);
      r.responder.respond(failed(s, "the clipboard"));
    }
  };
  rt.register_op("clipboard.readText", {}, [clip_read](Request &r) { clip_read(r, TUREEN_CLIP_TEXT); });
  rt.register_op("clipboard.readHtml", {}, [clip_read](Request &r) { clip_read(r, TUREEN_CLIP_HTML); });
  rt.register_op("clipboard.readImage", {}, [clip_read](Request &r) { clip_read(r, TUREEN_CLIP_PNG); });
  auto clip_write = [](Request &r, tureen_clip_kind kind, const std::string &data, const char *alt) {
    tureen_status s = tureen_pal_clipboard_write(kind, abi_data(data), data.size(), alt);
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
    constexpr std::string_view kPng = "\x89PNG\r\n\x1a\n"sv;
    if (r.body.substr(0, kPng.size()) != kPng)
      return r.responder.respond(Result::error(code::kInvalidArgument, "the image must be PNG bytes"));
    clip_write(r, TUREEN_CLIP_PNG, std::string(r.body), nullptr);
  });

  // ---- shell ----
  // Opens a document or folder that already exists and is in the fs:read
  // scope. Symlinks are resolved first. Programs and application bundles are
  // refused by the PAL, which also never passes the path through a shell.
  auto open_existing_path = [&rt](Request &r, const std::string &path, bool reveal) {
    auto resolved = resolve_path(path);
    if (!resolved)
      return r.responder.respond(Result::error(code::kInvalidArgument, "path: expected an absolute path"));
    std::error_code ec;
    auto st = std::filesystem::status(std::filesystem::u8path(*resolved), ec);
    if (ec || !(std::filesystem::is_regular_file(st) || std::filesystem::is_directory(st)))
      return r.responder.respond(Result::error(code::kNotFound, "path: expected an existing file or folder"));
    if (!allow_path(rt, r, "fs:read", *resolved)) return;
    tureen_status s = reveal ? tureen_pal_reveal_path(resolved->c_str()) : tureen_pal_open_path(resolved->c_str());
    r.responder.respond(s == TUREEN_OK ? Result::ok() : failed(s, reveal ? "revealing the path" : "opening the path"));
  };
  rt.register_op("shell.open", {}, [open_existing_path](Request &r) {
    const json::Value *url = r.args.get("url");
    const json::Value *path = r.args.get("path");
    if ((url != nullptr) == (path != nullptr))
      return r.responder.respond(Result::error(code::kInvalidArgument, "pass exactly one of url and path"));
    if (path) return open_existing_path(r, path->text(), false);
    const std::string &text = url->text();
    static const char *kSchemes[] = {"http://", "https://", "mailto:", "file://"};
    bool ok = false;
    for (const char *s : kSchemes) ok = ok || text.rfind(s, 0) == 0;
    if (!ok || !scoped_url(text))
      return r.responder.respond(
          Result::error(code::kInvalidArgument, "url: only http, https, mailto and file URLs are opened"));
    tureen_status s = tureen_pal_open_uri(text.c_str());
    r.responder.respond(s == TUREEN_OK ? Result::ok() : failed(s, "opening the URL"));
  });
  rt.register_op("shell.reveal", {}, [open_existing_path](Request &r) {
    open_existing_path(r, r.args.get("path")->text(), true);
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
  auto rebuild_menu = [&rt](uint64_t wid, const std::vector<MenuNode> &model) {
    tureen_window *w = rt.native_window(wid);
    if (!w) return TUREEN_INVALID_ARGUMENT;
    MenuTree t;
    std::vector<tureen_menu_item> *items = nullptr;
    emit_menu(t, model, items);
    return tureen_pal_window_set_menu(w, items ? items->data() : nullptr, items ? items->size() : 0);
  };
  rt.register_op("menu.setWindowMenu", {}, [&rt, d, rebuild_menu](Request &r) {
    tureen_window *w = rt.native_window(r.window_id);
    if (!w) return r.responder.respond(Result::error(code::kNotFound, "the window is gone"));
    std::vector<MenuNode> model;
    size_t total = 0;
    std::set<std::string> ids;
    std::string error;
    if (!parse_menu(*r.args.get("items"), 1, true, model, total, &ids, error))
      return r.responder.respond(Result::error(code::kInvalidArgument, error));
    tureen_status s = rebuild_menu(r.window_id, model);
    if (s != TUREEN_OK) return r.responder.respond(failed(s, "window menus"));
    d->menus[r.window_id] = std::move(model);
    r.responder.respond(Result::ok());
  });
  rt.register_op("menu.setItem", {}, [&rt, d, rebuild_menu](Request &r) {
    tureen_window *w = rt.native_window(r.window_id);
    if (!w) return r.responder.respond(Result::error(code::kNotFound, "the window is gone"));
    const json::Value *idv = r.args.get("id");
    if (!idv || !idv->is_string() || idv->text().empty() || idv->text().size() > 64)
      return r.responder.respond(Result::error(code::kInvalidArgument, "id: expected 1-64 characters"));
    auto it = d->menus.find(r.window_id);
    if (it == d->menus.end())
      return r.responder.respond(Result::error(code::kNotFound, "no window menu is set"));
    MenuNode *node = find_menu_node(it->second, idv->text());
    if (!node)
      return r.responder.respond(Result::error(code::kNotFound, "no menu item with id \"" + idv->text() + "\""));
    if (!node->role.empty())
      return r.responder.respond(Result::error(code::kInvalidArgument, "a role item cannot be changed by id"));
    if (node->submenu)
      return r.responder.respond(
          Result::error(code::kInvalidArgument, "a submenu parent cannot be changed by menu.setItem; use menu.setSubmenuItems"));
    MenuNode old = *node;
    MenuNode updated = old;
    for (const auto &f : r.args.fields()) {
      const std::string &k = f.first;
      const json::Value &v = f.second;
      if (k == "id") continue;
      if (k == "label" && v.is_string() && v.text().size() <= 256 && v.text() != "-") {
        for (char c : v.text())
          if (static_cast<unsigned char>(c) < 0x20)
            return r.responder.respond(Result::error(code::kInvalidArgument, "label: control characters"));
        updated.label = v.text();
      } else if (k == "enabled" && v.is_bool()) {
        updated.enabled = v.as_bool();
      } else if (k == "checked" && v.is_bool() && node->checked >= 0) {
        updated.checked = v.as_bool();
      } else if (k == "accelerator" && v.is_string() && v.text().size() <= 32) {
        updated.accelerator = v.text();
      } else {
        return r.responder.respond(Result::error(code::kInvalidArgument, "invalid field \"" + k + "\""));
      }
    }
    *node = std::move(updated);
    tureen_status s = rebuild_menu(r.window_id, it->second);
    if (s != TUREEN_OK) {
      *node = std::move(old);
      r.responder.respond(failed(s, "window menus"));
      return;
    }
    r.responder.respond(Result::ok());
  });
  rt.register_op("menu.setSubmenuItems", {}, [&rt, d, rebuild_menu](Request &r) {
    tureen_window *w = rt.native_window(r.window_id);
    if (!w) return r.responder.respond(Result::error(code::kNotFound, "the window is gone"));
    const json::Value *idv = r.args.get("id");
    if (!idv || !idv->is_string() || idv->text().empty() || idv->text().size() > 64)
      return r.responder.respond(Result::error(code::kInvalidArgument, "id: expected 1-64 characters"));
    auto it = d->menus.find(r.window_id);
    if (it == d->menus.end())
      return r.responder.respond(Result::error(code::kNotFound, "no window menu is set"));
    int depth = 0;
    MenuNode *node = find_menu_node(it->second, idv->text(), &depth);
    if (!node)
      return r.responder.respond(Result::error(code::kNotFound, "no menu item with id \"" + idv->text() + "\""));
    if (!node->submenu)
      return r.responder.respond(Result::error(code::kInvalidArgument, "the item is not a submenu"));
    std::vector<MenuNode> replacement;
    size_t total = count_menu_nodes(it->second) - count_menu_nodes(node->items);
    std::set<std::string> ids;
    collect_menu_ids(it->second, node, ids);
    if (!node->id.empty()) ids.insert(node->id);
    std::string error;
    if (!parse_menu(*r.args.get("items"), depth + 1, false, replacement, total, &ids, error))
      return r.responder.respond(Result::error(code::kInvalidArgument, error));
    std::vector<MenuNode> old = std::move(node->items);
    node->items = std::move(replacement);
    tureen_status s = rebuild_menu(r.window_id, it->second);
    if (s != TUREEN_OK) {
      node->items = std::move(old);
      return r.responder.respond(failed(s, "window menus"));
    }
    r.responder.respond(Result::ok());
  });
  rt.register_op("menu.popup", kInteractive, [&rt](Request &r) {
    tureen_window *w = rt.native_window(r.window_id);
    if (!w) return r.responder.respond(Result::error(code::kNotFound, "the window is gone"));
    auto t = std::make_unique<MenuTree>();
    std::string error;
    std::vector<tureen_menu_item> *items = nullptr;
    if (!build_menu(*t, *r.args.get("items"), items, error))
      return r.responder.respond(Result::error(code::kInvalidArgument, error));
    struct Call {
      Responder resp;
      std::unique_ptr<MenuTree> tree;
    };
    safety::Handle<Call> call = park(Call{r.responder, std::move(t)});
    if (!call.valid()) return r.responder.respond(failed(TUREEN_ERROR, "context menus"));
    tureen_status s = tureen_pal_window_popup_menu(
        w, items->data(), items->size(),
        [](void *c, tureen_status st, const char *id) {
          std::optional<Call> pc = unpark<Call>(c);
          if (!pc) return;
          if (st != TUREEN_OK) return pc->resp.respond(failed(st, "context menus"));
          pc->resp.respond(Result::ok(json::Value::string(id ? id : "")));
        },
        call.to_context());
    if (s != TUREEN_OK) {
      forget(call);
      r.responder.respond(failed(s, "context menus"));
    }
  });

  // ---- dragdrop ----
  auto set_drop = [&rt, d](Request &r, bool on) {
    tureen_window *w = rt.native_window(r.window_id);
    if (!w) return r.responder.respond(Result::error(code::kNotFound, "the window is gone"));
    tureen_status s = tureen_pal_window_set_drop(w, on);
    if (s != TUREEN_OK) return r.responder.respond(failed(s, "file drops"));
    if (on) {
      d->drop_windows.insert(r.window_id);
      d->drag_at.erase(r.window_id);
      // Omitted grant: keep the mode already set, so enabling drops again
      // (the Tauri shim does it on every onDragDropEvent) never widens or
      // silently resets a persistent grant. The first enable starts at none.
      if (const json::Value *g = r.args.get("grant")) {
        std::string grant = g->text();
        d->drop_grants[r.window_id] = grant == "session" || grant == "persistent" ? grant : "none";
      }
    } else {
      d->drop_windows.erase(r.window_id);
      d->drop_grants.erase(r.window_id);
      d->drag_at.erase(r.window_id);
    }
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
    if (!build_menu(t, it ? *it : none, items, error))
      return r.responder.respond(Result::error(code::kInvalidArgument, error));
    std::string tooltip = str_arg(r, "tooltip");
    tureen_status s = tureen_pal_tray_set(tooltip.c_str(),
                                          r.body.empty() ? nullptr : abi_data(r.body),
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
      // Used only after resp.cancelled() is false, which also means that the
      // runtime still exists (callbacks run on the main thread, like ~Runtime).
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
        req.body = abi_data(c->body);
        req.body_len = c->body.size();
        int64_t left = c->timeout_ms - (tureen_pal_now_ns() / 1000000 - c->started_ms);
        if (left <= 0) return c->resp.respond(Result::error(code::kTimeout, "timed out"));
        req.timeout_ms = static_cast<uint32_t>(left);
        req.max_bytes = c->max_bytes;
        safety::Handle<std::shared_ptr<Call>> holder = park(c);
        if (!holder.valid()) return c->resp.respond(failed(TUREEN_ERROR, "http"));
        c->handle = tureen_pal_http_request(&req, &Step::done, holder.to_context());
        if (!c->handle) {
          forget(holder);
          c->resp.respond(unsupported("http"));
        } else c->resp.on_cancel([handle = c->handle] { tureen_pal_http_cancel(handle); });
      }
      static void done(void *ctx, tureen_status st, int status, const char *hdrs, const uint8_t *body, size_t len,
                       const char *error) {
        std::optional<std::shared_ptr<Call>> holder = unpark<std::shared_ptr<Call>>(ctx);
        if (!holder || !*holder) return;
        std::shared_ptr<Call> c = std::move(*holder);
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
        if (len > c->max_bytes) return c->resp.respond(Result::error(code::kLimit, "response exceeds maxBytes"));
        std::optional<std::string_view> received = abi_bytes(body, len);
        if (!received) return c->resp.respond(Result::error(code::kNetwork, "HTTP request failed"));
        std::string data(*received);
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
