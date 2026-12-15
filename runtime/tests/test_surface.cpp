// Optional surface module against the fake PAL: permissions, window scopes,
// validation, geometry clipping, lifecycle and the trusted CPU frame sink.
#include <cstdio>
#include <memory>
#include <string>

#include "check.h"
#include "core_modules.h"
#include "fake_pal.h"
#include "manifest.h"
#include "ops.h"
#include "runtime.h"
#include "std_modules.h"
#include "surface.h"

using namespace tureen;

namespace {

bool contains(const std::string &s, const std::string &part) { return s.find(part) != std::string::npos; }

struct Fixture {
  std::unique_ptr<Runtime> rt;
  StdContext ctx;
  tureen_window *w = nullptr;
  uint64_t wid = 0;
  int next_id = 1;

  explicit Fixture(Profile profile = Profile::Full, const std::string &permissions = R"("surface:*","event:emit")",
                   const std::string &scopes = R"({"window":{"allow":["main"]}})") {
    fake::reset();
    std::string manifest = R"({
      "app": {"id": "dev.tureen.tests.surface", "version": "1.0.0"},
      "capabilities": [{
        "id": "all", "windows": ["*"],
        "permissions": [)" + permissions + R"(],
        "scopes": )" + scopes + R"(
      }]
    })";
    std::string error;
    auto m = parse_manifest(manifest, error);
    CHECK(m.has_value());
    if (!m) std::printf("manifest: %s\n", error.c_str());
    rt = std::make_unique<Runtime>();
    policy::Policy p;
    p.capabilities = m->capabilities;
    rt->set_policy(std::move(p));
    rt->set_dev_mode(true);
    ctx.app = m->app;
    register_core_modules(*rt, ctx.app, ctx.dirs);
    register_std_modules(*rt, ctx, profile);
    CHECK(rt->init() == TUREEN_OK);
    WindowOptions opts;
    opts.label = "main";
    opts.width = 800;
    opts.height = 600;
    auto id = rt->open_window(opts);
    CHECK(id.has_value());
    wid = id.value_or(0);
    w = fake::window(0);
  }
  ~Fixture() {
    if (rt) fake::settle([&] { return rt->stats().tasks_alive == 0; }, 5000);
    for (int i = 0; i < 3; i++) fake::drain_once(1);
    rt.reset();
    fake::reset();
  }
  std::string call_op(const std::string &op, const std::string &args = "{}", tureen_window *win = nullptr) {
    std::string msg = R"({"k":"call","id":)" + std::to_string(next_id++) + R"(,"op":")" + op + R"(","args":)" +
                      args + "}";
    int t = fake::send(win ? win : w, msg);
    fake::settle([&] { return fake::reply(t).has_value(); }, 10000);
    return fake::reply(t).value_or("<none>");
  }
  bool ok(const std::string &reply) {
    bool good = contains(reply, R"("ok":true)");
    if (!good) std::printf("  reply: %.400s\n", reply.c_str());
    return good;
  }
  SurfaceManager &manager() { return *rt->surface_manager(); }
  bool events_contain(const std::string &part) {
    for (const auto &e : fake::evaluated(w))
      if (contains(e, part)) return true;
    return false;
  }
  json::Value value(const std::string &reply) {
    auto p = json::parse(reply);
    CHECK(p.ok());
    const json::Value *v = p.ok() ? p.value.get("value") : nullptr;
    CHECK(v != nullptr);
    return v ? *v : json::Value();
  }
  std::string error_code(const std::string &reply) {
    auto p = json::parse(reply);
    if (!p.ok()) return "";
    const json::Value *e = p.value.get("error");
    const json::Value *c = e ? e->get("code") : nullptr;
    return c && c->is_string() ? c->text() : std::string();
  }
};

std::string create_args(const std::string &id, int width = 320, int height = 180,
                        const std::string &rect = R"({"x":100,"y":50,"width":640,"height":360})") {
  return R"({"id":")" + id + R"(","width":)" + std::to_string(width) + R"(,"height":)" + std::to_string(height) +
         R"(,"rect":)" + rect + "}";
}

}  // namespace

TEST(capabilities_and_permission_gate) {
  {
    Fixture f(Profile::Full, R"("event:emit")");
    auto r = f.call_op("surface.getCapabilities");
    CHECK(f.error_code(r) == code::kPermissionDenied);
    r = f.call_op("surface.create", create_args("preview"));
    CHECK(f.error_code(r) == code::kPermissionDenied);
  }
  {
    Fixture f(Profile::Full, R"("surface:read")");
    auto r = f.call_op("surface.getCapabilities");
    CHECK(f.ok(r));
    auto v = f.value(r);
    CHECK(v.get("available") && v.get("available")->as_bool());
    CHECK(v.get("maxSurfaces") && v.get("maxSurfaces")->as_int().value_or(0) == 8);
    auto backends = v.get("backends");
    CHECK(backends && backends->is_array() && backends->items().size() == 1);
    CHECK(backends && backends->items().size() == 1 && backends->items()[0].get("name")->text() == "fake");
    CHECK(backends && backends->items().size() == 1 &&
          backends->items()[0].get("transparent")->as_bool());
    // surface:read does not grant surface:control.
    r = f.call_op("surface.create", create_args("preview"));
    CHECK(f.error_code(r) == code::kPermissionDenied);
  }
}

TEST(create_geometry_list_and_destroy) {
  Fixture f;
  auto r = f.call_op("surface.create",
                     create_args("preview", 320, 180, R"({"x":700,"y":500,"width":200,"height":200})"));
  CHECK(f.ok(r));
  CHECK(f.value(r).get("id") && f.value(r).get("id")->text() == "preview");
  CHECK_EQ(fake::surfaces_created(), 1);
  CHECK_EQ(fake::surfaces().size(), 1u);
  // Clipped to the 800x600 window; requested corner radius is clamped later.
  auto surf = fake::surfaces()[0];
  CHECK_EQ(surf.rect_x, 700.0);
  CHECK_EQ(surf.rect_y, 500.0);
  CHECK_EQ(surf.rect_w, 100.0);
  CHECK_EQ(surf.rect_h, 100.0);

  auto list = f.value(f.call_op("surface.list"));
  CHECK(list.is_array() && list.items().size() == 1);
  auto item = list.items()[0];
  CHECK(item.get("id")->text() == "preview");
  CHECK(item.get("pixelWidth")->as_int().value_or(0) == 320);
  CHECK(item.get("pixelHeight")->as_int().value_or(0) == 180);
  CHECK(item.get("visible")->as_bool());
  CHECK(item.get("hasFrame")->as_bool() == false);
  CHECK(item.get("rect")->get("width")->text() == "100");

  // Duplicate id.
  r = f.call_op("surface.create", create_args("preview"));
  CHECK(f.error_code(r) == code::kAlreadyExists);
  // Invalid ids, rects, radius, format and area.
  CHECK(f.error_code(f.call_op("surface.create", create_args("Bad!"))) == code::kInvalidArgument);
  CHECK(f.error_code(f.call_op("surface.create",
                               R"({"id":"","width":10,"height":10,"rect":{"x":0,"y":0,"width":10,"height":10}})")) ==
        code::kInvalidArgument);
  r = f.call_op("surface.create",
                R"({"id":"neg","width":10,"height":10,"rect":{"x":0,"y":0,"width":0,"height":10}})");
  CHECK(f.error_code(r) == code::kInvalidArgument);
  r = f.call_op("surface.create",
                R"({"id":"rad","width":10,"height":10,"rect":{"x":0,"y":0,"width":10,"height":10},"cornerRadius":-1})");
  CHECK(f.error_code(r) == code::kInvalidArgument);
  r = f.call_op("surface.create",
                R"({"id":"fmt","width":10,"height":10,"rect":{"x":0,"y":0,"width":10,"height":10},"pixelFormat":"rgb565"})");
  CHECK(f.error_code(r) == code::kInvalidArgument);
  r = f.call_op("surface.create", create_args("area", 8000, 8000));
  CHECK(f.error_code(r) == code::kLimit);

  // setRect clips, optional cornerRadius keeps or replaces, radius clamps.
  r = f.call_op("surface.setRect",
                R"({"id":"preview","rect":{"x":-20,"y":-10,"width":200,"height":250},"cornerRadius":80})");
  CHECK(f.ok(r));
  surf = fake::surfaces()[0];
  CHECK_EQ(surf.rect_x, 0.0);
  CHECK_EQ(surf.rect_y, 0.0);
  CHECK_EQ(surf.rect_w, 180.0);
  CHECK_EQ(surf.rect_h, 240.0);
  CHECK_EQ(surf.corner_radius, 80.0);
  r = f.call_op("surface.setRect", R"({"id":"preview","rect":{"x":10,"y":20,"width":100,"height":40}})");
  CHECK(f.ok(r));
  surf = fake::surfaces()[0];
  CHECK_EQ(surf.rect_x, 10.0);
  CHECK_EQ(surf.rect_h, 40.0);
  CHECK_EQ(surf.corner_radius, 20.0);  // clamped to half the shorter side, request stayed 80

  // Visibility and z-order.
  CHECK(f.ok(f.call_op("surface.setVisible", R"({"id":"preview","visible":false})")));
  CHECK(!fake::surfaces()[0].visible);
  CHECK(f.ok(f.call_op("surface.setVisible", R"({"id":"preview","visible":true})")));
  CHECK(fake::surfaces()[0].visible);
  CHECK(f.ok(f.call_op("surface.setZOrder", R"({"id":"preview","z":12})")));
  CHECK_EQ(fake::surfaces()[0].z, 12);
  CHECK(f.error_code(f.call_op("surface.setZOrder", R"({"id":"preview","z":1000})")) == code::kInvalidArgument);
  CHECK(f.error_code(f.call_op("surface.setVisible", R"({"id":"missing","visible":true})")) == code::kNotFound);

  // Destroy twice: second is E_NOT_FOUND; native layer was released once.
  CHECK(f.ok(f.call_op("surface.destroy", R"({"id":"preview"})")));
  CHECK_EQ(fake::surfaces_destroyed(), 1);
  CHECK_EQ(fake::surfaces().size(), 0u);
  CHECK(f.error_code(f.call_op("surface.destroy", R"({"id":"preview"})")) == code::kNotFound);
  CHECK(f.value(f.call_op("surface.list")).items().empty());
}

TEST(limits_and_window_scope) {
  Fixture f;
  // Window scope constrains the target label even when the operation is
  // otherwise permitted.
  {
    WindowOptions opts;
    opts.label = "other";
    auto id = f.rt->open_window(opts);
    CHECK(id.has_value());
  }
  auto r = f.call_op("surface.getCapabilities", R"({"window":"other"})");
  CHECK(f.error_code(r) == code::kPermissionDenied);
  CHECK(contains(r, "scope-not-allowed"));
  r = f.call_op("surface.create", R"({"id":"x","window":"other","width":10,"height":10,"rect":{"x":0,"y":0,"width":5,"height":5}})");
  CHECK(f.error_code(r) == code::kPermissionDenied);
  // Explicitly naming the allowed window works.
  CHECK(f.ok(f.call_op("surface.getCapabilities", R"({"window":"main"})")));

  for (int i = 0; i < SurfaceManager::kMaxSurfaces; ++i) {
    auto rr = f.call_op("surface.create", create_args("s" + std::to_string(i), 8, 8,
                                                      R"({"x":0,"y":0,"width":8,"height":8})"));
    CHECK(f.ok(rr));
  }
  r = f.call_op("surface.create", create_args("overflow", 8, 8, R"({"x":0,"y":0,"width":8,"height":8})"));
  CHECK(f.error_code(r) == code::kLimit);
}

TEST(lifecycle_navigation_and_close) {
  Fixture f;
  CHECK(f.ok(f.call_op("surface.create", create_args("a"))));
  CHECK(f.ok(f.call_op("surface.create", create_args("b"))));
  CHECK_EQ(fake::surfaces().size(), 2u);
  fake::new_document(f.w);
  CHECK_EQ(fake::surfaces().size(), 0u);
  CHECK_EQ(fake::surfaces_destroyed(), 2);
  CHECK(f.value(f.call_op("surface.list")).items().empty());
  CHECK(!f.events_contain("surface.lost"));

  CHECK(f.ok(f.call_op("surface.create", create_args("a"))));
  CHECK_EQ(fake::surfaces().size(), 1u);
  fake::force_close(f.w);
  CHECK_EQ(fake::surfaces().size(), 0u);
  CHECK_EQ(fake::surfaces_destroyed(), 3);
}

TEST(frame_sink_and_loss) {
  Fixture f;
  CHECK(f.ok(f.call_op("surface.create",
                       R"({"id":"frame","width":4,"height":4,"rect":{"x":0,"y":0,"width":40,"height":40},"pixelFormat":"rgba8"})")));
  std::string error;
  std::vector<uint8_t> pixels(4 * 4 * 4, 0x7f);
  SurfaceFrame frame;
  frame.width = 4;
  frame.height = 4;
  frame.stride = 16;
  frame.format = TUREEN_SURFACE_FORMAT_RGBA8;
  frame.color_space = TUREEN_SURFACE_COLOR_SPACE_SRGB;
  frame.sequence = 1;

  auto rejected = [&](SurfaceFrame bad, const uint8_t *p, size_t len) {
    error.clear();
    return f.manager().submit_cpu(f.wid, "frame", bad, p, len, &error) != TUREEN_OK;
  };
  SurfaceFrame bad = frame;
  bad.width = 3;
  CHECK(rejected(bad, pixels.data(), pixels.size()));
  bad = frame;
  bad.format = TUREEN_SURFACE_FORMAT_BGRA8;
  CHECK(rejected(bad, pixels.data(), pixels.size()));
  bad = frame;
  bad.stride = 12;
  CHECK(rejected(bad, pixels.data(), pixels.size()));
  CHECK(rejected(frame, pixels.data(), pixels.size() - 1));
  CHECK(rejected(frame, nullptr, pixels.size()));

  CHECK(f.manager().submit_cpu(f.wid, "frame", frame, pixels.data(), pixels.size(), &error) == TUREEN_OK);
  CHECK(fake::surfaces()[0].frames == 1);
  CHECK_EQ(fake::surfaces()[0].last_frame.size(), pixels.size());
  CHECK(f.value(f.call_op("surface.list")).items()[0].get("hasFrame")->as_bool());

  // Surface loss clears the frame, emits lossless once and rejects frames.
  f.manager().mark_lost(f.wid, "frame", "producer-ended");
  CHECK(fake::surfaces().empty());
  CHECK(f.events_contain("surface.lost"));
  CHECK(f.events_contain("producer-ended"));
  auto info = f.manager().list(f.wid);
  CHECK(info.size() == 1 && info[0].lost && !info[0].has_frame);
  size_t events_before = fake::evaluated(f.w).size();
  f.manager().mark_lost(f.wid, "frame", "producer-ended");
  CHECK_EQ(fake::evaluated(f.w).size(), events_before);
  CHECK(f.manager().submit_cpu(f.wid, "frame", frame, pixels.data(), pixels.size(), &error) ==
        TUREEN_UNSUPPORTED);
  CHECK(f.ok(f.call_op("surface.destroy", R"({"id":"frame"})")));

  // A page cannot spoof the native event.
  auto spoof = f.call_op("event.emit", R"({"name":"surface.lost","payload":{"id":"x","reason":"gpu-reset"}})");
  CHECK(f.error_code(spoof) == code::kPermissionDenied);
}

TEST(unavailable_backend_and_profiles) {
  {
    Fixture f;
    fake::set_surface_available(false, "public-api-transparency-unavailable");
    auto caps = f.value(f.call_op("surface.getCapabilities"));
    CHECK(caps.get("available") && !caps.get("available")->as_bool());
    CHECK(caps.get("reason") && caps.get("reason")->text() == "public-api-transparency-unavailable");
    CHECK(caps.get("backends")->items().empty());
    auto r = f.call_op("surface.create", create_args("preview"));
    CHECK(f.error_code(r) == code::kUnsupported);
    CHECK(contains(r, "public-api-transparency-unavailable"));
    CHECK_EQ(fake::surfaces_created(), 0);
  }
  for (Profile p : {Profile::Minimal, Profile::Standard}) {
    Fixture f(p);
    auto r = f.call_op("surface.getCapabilities");
    CHECK(f.error_code(r) == code::kUnsupported);
  }
}

TEST(metadata_for_tooling) {
  Fixture f;
  CHECK(f.ok(f.call_op("surface.create",
                       R"({"id":"preview","width":10,"height":20,"rect":{"x":5.5,"y":6,"width":40,"height":30},"visible":false,"z":3})")));
  auto md = f.manager().metadata(f.wid);
  CHECK(md.is_array() && md.items().size() == 1);
  const auto &s = md.items()[0];
  CHECK(s.get("id")->text() == "preview");
  CHECK(s.get("rect")->get("x")->text() == "5.5");
  CHECK(s.get("pixelWidth")->as_int().value_or(0) == 10);
  CHECK(s.get("pixelHeight")->as_int().value_or(0) == 20);
  CHECK(s.get("visible")->as_bool() == false);
  CHECK(s.get("z")->as_int().value_or(0) == 3);
  CHECK(s.get("hasFrame")->as_bool() == false);
}

TEST_MAIN
