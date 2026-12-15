// Optional surface module (ADR 0017, specs/core/NATIVE_SURFACES.md).
// Experimental presentation-only slice: the page controls geometry, visibility,
// z-order and lifecycle. No page operation submits frames; trusted in-process
// producers use SurfaceManager::submit_cpu().
#include <memory>
#include <optional>
#include <string>

#include "std_modules.h"
#include "surface.h"
#include "tureen/pal_surface.h"

namespace tureen::mod {

namespace {

std::optional<uint64_t> target_window(Runtime &rt, Request &r, std::string *missing = nullptr) {
  const json::Value *w = r.args.get("window");
  if (!w) return r.window_id;
  auto id = rt.window_by_label(w->text());
  if (!id && missing) *missing = w->text();
  return id;
}

void respond_not_found(Request &r, const std::string &label) {
  r.responder.respond(Result::error(code::kNotFound, "no window with label \"" + label + "\""));
}

bool parse_rect(const json::Value &v, SurfaceRect &out, std::string &error) {
  if (!v.is_object()) {
    error = "rect: expected an object";
    return false;
  }
  const char *names[] = {"x", "y", "width", "height"};
  double values[4] = {};
  for (int i = 0; i < 4; ++i) {
    const json::Value *f = v.get(names[i]);
    if (!f || !surface_number(*f, &values[i])) {
      error = std::string("rect.") + names[i] + ": expected a finite number";
      return false;
    }
  }
  out = {values[0], values[1], values[2], values[3]};
  return true;
}

json::Value capabilities_json(const SurfaceCapabilities &c) {
  json::Value o = json::Value::object();
  o.set("available", json::Value::boolean(c.available));
  if (!c.reason.empty()) o.set("reason", json::Value::string(c.reason));
  json::Value backends = json::Value::array();
  for (const auto &b : c.backends) {
    json::Value item = json::Value::object();
    item.set("name", json::Value::string(b.name));
    item.set("gpu", json::Value::boolean(b.gpu));
    item.set("cpuFrames", json::Value::boolean(b.cpu_frames));
    item.set("gpuImport", json::Value::boolean(b.gpu_import));
    item.set("transparent", json::Value::boolean(b.transparent));
    backends.push(std::move(item));
  }
  o.set("backends", std::move(backends));
  json::Value formats = json::Value::array();
  for (const auto &f : c.formats) formats.push(json::Value::string(f));
  o.set("formats", std::move(formats));
  json::Value spaces = json::Value::array();
  for (const auto &s : c.color_spaces) spaces.push(json::Value::string(s));
  o.set("colorSpaces", std::move(spaces));
  o.set("maxSurfaces", json::Value::number(c.max_surfaces));
  o.set("maxWidth", json::Value::number(c.max_width));
  o.set("maxHeight", json::Value::number(c.max_height));
  o.set("cornerRadius", json::Value::boolean(c.corner_radius));
  return o;
}

}  // namespace

void register_surface(Runtime &rt) {
  auto manager = std::make_shared<SurfaceManager>(rt);
  rt.set_surface_manager(manager);
  rt.on_document_changed([manager](uint64_t id) { manager->document_changed(id); });
  rt.on_window_closed([manager](uint64_t id) { manager->window_closed(id); });
  rt.on_window_geometry_changed([manager](uint64_t id) { manager->window_geometry_changed(id); });

  rt.register_op("surface.getCapabilities", {}, [&rt, manager](Request &r) {
    std::string missing;
    auto id = target_window(rt, r, &missing);
    if (!id) return respond_not_found(r, missing);
    r.responder.respond(Result::ok(capabilities_json(manager->capabilities(*id))));
  });

  rt.register_op("surface.list", {}, [&rt, manager](Request &r) {
    std::string missing;
    auto id = target_window(rt, r, &missing);
    if (!id) return respond_not_found(r, missing);
    r.responder.respond(Result::ok(manager->metadata(*id)));
  });

  rt.register_op("surface.create", {}, [&rt, manager](Request &r) {
    std::string missing;
    auto id = target_window(rt, r, &missing);
    if (!id) return respond_not_found(r, missing);
    SurfaceCreateRequest req;
    const json::Value *v = r.args.get("id");
    req.id = v ? v->text() : std::string();
    req.width = static_cast<int>(r.args.get("width")->as_int().value_or(0));
    req.height = static_cast<int>(r.args.get("height")->as_int().value_or(0));
    std::string error;
    if (!parse_rect(*r.args.get("rect"), req.rect, error)) {
      r.responder.respond(Result::error(code::kInvalidArgument, "surface.create: " + error));
      return;
    }
    if (const json::Value *cr = r.args.get("cornerRadius")) {
      if (!surface_number(*cr, &req.corner_radius)) {
        r.responder.respond(Result::error(code::kInvalidArgument,
                                          "surface.create: cornerRadius must be a finite number"));
        return;
      }
    }
    if (const json::Value *pf = r.args.get("pixelFormat")) {
      if (pf->text() == "bgra8") req.format = TUREEN_SURFACE_FORMAT_BGRA8;
      else if (pf->text() == "rgba8") req.format = TUREEN_SURFACE_FORMAT_RGBA8;
      else {
        r.responder.respond(Result::error(code::kInvalidArgument, "surface.create: unknown pixelFormat"));
        return;
      }
    }
    if (const json::Value *cs = r.args.get("colorSpace")) {
      if (cs->text() == "srgb") req.color_space = TUREEN_SURFACE_COLOR_SPACE_SRGB;
      else {
        r.responder.respond(Result::error(code::kInvalidArgument, "surface.create: unsupported colorSpace"));
        return;
      }
    }
    if (const json::Value *vis = r.args.get("visible")) req.visible = vis->as_bool();
    if (const json::Value *z = r.args.get("z")) req.z = static_cast<int>(z->as_int().value_or(0));
    r.responder.respond(manager->create(*id, req));
  });

  rt.register_op("surface.setRect", {}, [&rt, manager](Request &r) {
    std::string missing;
    auto id = target_window(rt, r, &missing);
    if (!id) return respond_not_found(r, missing);
    std::string error;
    SurfaceRect rect;
    if (!parse_rect(*r.args.get("rect"), rect, error)) {
      r.responder.respond(Result::error(code::kInvalidArgument, "surface.setRect: " + error));
      return;
    }
    std::optional<double> radius;
    if (const json::Value *cr = r.args.get("cornerRadius")) {
      double d = 0;
      if (!surface_number(*cr, &d)) {
        r.responder.respond(Result::error(code::kInvalidArgument,
                                          "surface.setRect: cornerRadius must be a finite number"));
        return;
      }
      radius = d;
    }
    const std::string &sid = r.args.get("id")->text();
    r.responder.respond(manager->set_rect(*id, sid, rect, radius));
  });

  rt.register_op("surface.setVisible", {}, [&rt, manager](Request &r) {
    std::string missing;
    auto id = target_window(rt, r, &missing);
    if (!id) return respond_not_found(r, missing);
    const std::string &sid = r.args.get("id")->text();
    bool visible = r.args.get("visible")->as_bool();
    r.responder.respond(manager->set_visible(*id, sid, visible));
  });

  rt.register_op("surface.setZOrder", {}, [&rt, manager](Request &r) {
    std::string missing;
    auto id = target_window(rt, r, &missing);
    if (!id) return respond_not_found(r, missing);
    const std::string &sid = r.args.get("id")->text();
    int z = static_cast<int>(r.args.get("z")->as_int().value_or(0));
    r.responder.respond(manager->set_z(*id, sid, z));
  });

  rt.register_op("surface.destroy", {}, [&rt, manager](Request &r) {
    std::string missing;
    auto id = target_window(rt, r, &missing);
    if (!id) return respond_not_found(r, missing);
    const std::string &sid = r.args.get("id")->text();
    r.responder.respond(manager->destroy(*id, sid));
  });
}

}  // namespace tureen::mod
