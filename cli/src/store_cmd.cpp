// `tureen runtime`, `tureen cache` (alias `store`) and `tureen clean`
// (specs/core/RUNTIME_DISTRIBUTION.md#garbage-collection).
#include <cstdio>
#include <filesystem>

#include "store.h"

namespace tureen::cli::store {

using json::Value;
namespace fs = std::filesystem;

namespace {

bool wants_json(const std::vector<std::string> &argv) {
  for (const auto &x : argv)
    if (x == "--json") return true;
  return false;
}

Value artifact_json(const Store &s, const Artifact &a) {
  Value o = Value::object();
  o.set("name", Value::string(a.id.name));
  o.set("version", Value::string(a.id.version));
  o.set("target", Value::string(a.id.target));
  o.set("profile", Value::string(a.id.profile));
  o.set("flavor", Value::string(a.id.flavor));
  o.set("manifest", Value::string(a.hash));
  uint64_t bytes = 0;
  for (const FileRef &f : a.files) bytes += f.size;
  o.set("bytes", Value::number(static_cast<int64_t>(bytes)));
  o.set("complete", Value::boolean(s.complete(a)));
  return o;
}

int runtime_fetch(const Args &a, bool json_out) {
  Error err;
  auto s = Store::open(err);
  if (!s) return report(err, json_out);
  std::string target = a.get("--target").value_or(host_target());
  if (!valid_target(target))
    return report({"E_USAGE", "unknown target " + target,
                   "use linux-x64, linux-arm64, windows-x64, windows-arm64, macos-arm64 or macos-x64", kUsage},
                  json_out);
  std::vector<std::string> flavors;
  std::string fl = a.get("--flavor").value_or(target == host_target() ? "all" : "release");
  if (fl == "all") flavors = {"release", "dev"};
  else if (fl == "release" || fl == "dev") flavors = {fl};
  else return report({"E_USAGE", "--flavor must be release, dev or all", "", kUsage}, json_out);
  auto version = a.get("--version");
  if (version && !valid_version(*version))
    return report({"E_USAGE", "invalid version " + *version, "", kUsage}, json_out);
  std::optional<std::string> project;
  const auto requested = a.get("--project");
  if (!a.has("--no-lock")) project = find_project(requested.value_or("."));
  if (requested && !project)
    return report({"E_NO_PROJECT", "no tureen.json at or above " + *requested, "", kConfig}, json_out);
  std::vector<LockEntry> lock;
  if (project) {
    auto l = read_lockfile(*project, err);
    if (!l) return report(err, json_out);
    lock = *l;
  }
  Error origin_err;
  auto origin = resolve_origin(a, origin_err);
  Value items = Value::array();
  for (const std::string &flavor : flavors) {
    const LockEntry *locked = nullptr;
    ArtifactId id = resolve_id(lock, "runtime", target, flavor, version, a.get("--profile"), &locked);
    Value r = Value::object();
    Error e = origin_err;
    auto art = ensure(*s, id, origin, a.has("--offline"), e, &r);
    if (!art) return report(e, json_out);
    if (locked && locked->manifest != art->hash)
      return report({"E_LOCK_MISMATCH",
                     id.label() + ": the signed manifest differs from the one recorded in tureen.lock",
                     "if the release was re-signed on purpose, delete the entry from tureen.lock", kVerification},
                    json_out);
    if (project && !lock_artifact(*s, *project, *art, e)) return report(e, json_out);
    Value o = artifact_json(*s, *art);
    for (const auto &f : r.fields()) o.set(f.first, f.second);
    items.push(std::move(o));
    if (!json_out)
      std::printf("%s %s (%s)\n", r.get("downloaded") && r.get("downloaded")->as_bool() ? "fetched" : "present",
                  id.label().c_str(), art->hash.substr(0, 16).c_str());
  }
  if (json_out) {
    Value out = Value::object();
    out.set("runtimes", std::move(items));
    out.set("project", project ? Value::string(*project) : Value());
    print_ok(out);
  } else if (project) {
    std::printf("locked in %s/tureen.lock\n", project->c_str());
  }
  return kOk;
}

int runtime_list(bool json_out) {
  Error err;
  auto s = Store::open(err);
  if (!s) return report(err, json_out);
  auto l = s->lock(false, err);
  if (!l) return report(err, json_out);
  Value items = Value::array();
  for (const Artifact &a : s->list()) {
    if (!json_out)
      std::printf("%-10s %-10s %-12s %-8s %-8s %s\n", a.id.name.c_str(), a.id.version.c_str(), a.id.target.c_str(),
                  a.id.profile.c_str(), a.id.flavor.c_str(), s->complete(a) ? "" : "(incomplete)");
    items.push(artifact_json(*s, a));
  }
  if (json_out) {
    Value out = Value::object();
    out.set("runtimes", std::move(items));
    print_ok(out);
  } else if (items.items().empty()) {
    std::printf("no runtimes in the store (%s)\n", s->home().c_str());
  }
  return kOk;
}

int cache_verify(bool json_out) {
  Error err;
  auto s = Store::open(err);
  if (!s) return report(err, json_out);
  auto l = s->lock(true, err);
  if (!l) return report(err, json_out);
  bool ok = false;
  Value v = s->verify(ok);
  if (json_out) {
    if (ok) {
      print_ok(v);
    } else {
      Value out = Value::object();
      out.set("ok", Value::boolean(false));
      Value e = Value::object();
      e.set("code", Value::string("E_STORE_CORRUPT"));
      e.set("message", Value::string("the store has corrupt blobs or invalid signatures"));
      out.set("error", std::move(e));
      for (const auto &f : v.fields()) out.set(f.first, f.second);
      std::printf("%s\n", json::write(out).c_str());
    }
  } else {
    std::printf("checked %lld blobs and %zu manifests\n", static_cast<long long>(v.get("blobsChecked")->as_int().value_or(0)),
                v.get("manifests")->items().size());
    for (const Value &p : v.get("problems")->items()) {
      const Value *what = p.get("blob") ? p.get("blob") : p.get("manifest");
      std::printf("  problem: %s: %s\n", what->text().c_str(), p.get("problem")->text().c_str());
    }
    if (ok) std::printf("store is intact\n");
  }
  return ok ? kOk : kVerification;
}

}  // namespace

int runtime_main(const std::vector<std::string> &argv) {
  bool json_out = wants_json(argv);
  std::string perr;
  auto a = parse_args(argv, {"--json", "--help", "--offline", "--no-lock"},
                      {"--version", "--target", "--profile", "--flavor", "--origin", "--project"}, perr);
  if (!a) return report({"E_USAGE", perr, "", kUsage}, json_out);
  std::string sub = a->positional.empty() ? "" : a->positional[0];
  if (a->has("--help") || sub.empty()) {
    std::printf(
        "Usage: tureen runtime <command> [--json]\n\n"
        "  list                  Runtimes in the store\n"
        "  fetch                 Download and verify a runtime into the store; inside a project,\n"
        "                        record it in tureen.lock and register the project\n"
        "      --version <v>     default: the locked version, else this CLI's version (%s)\n"
        "      --target <t>      default: %s\n"
        "      --profile <p>     default: minimal\n"
        "      --flavor <f>      release, dev or all (default: all for this host, release otherwise)\n"
        "      --origin <o>      https:// URL or directory (default: $TUREEN_RELEASE_ORIGIN)\n"
        "      --offline         use the store only\n"
        "      --no-lock         do not touch tureen.lock\n"
        "  verify                Same as `tureen cache verify`\n",
        version(), host_target().c_str());
    return sub.empty() && !a->has("--help") ? kUsage : kOk;
  }
  if (sub == "fetch") return runtime_fetch(*a, json_out);
  if (sub == "list") return runtime_list(json_out);
  if (sub == "verify") return cache_verify(json_out);
  return report({"E_USAGE", "unknown runtime command: " + sub, "see `tureen runtime --help`", kUsage}, json_out);
}

int cache_main(const std::vector<std::string> &argv) {
  bool json_out = wants_json(argv);
  std::string perr;
  auto a = parse_args(argv, {"--json", "--help", "--dry-run"}, {"--keep-latest", "--max-size"}, perr);
  if (!a) return report({"E_USAGE", perr, "", kUsage}, json_out);
  std::string sub = a->positional.empty() ? "" : a->positional[0];
  if (a->has("--help") || sub.empty()) {
    std::printf(
        "Usage: tureen cache <command> [--json]   (alias: tureen store)\n\n"
        "  status                Size, runtimes, registered projects, reclaimable bytes\n"
        "  gc                    Remove what no registered project uses\n"
        "      --keep-latest <n> newest versions kept per target and flavor (default 1)\n"
        "      --max-size <size> then drop unlocked versions until under this size\n"
        "      --dry-run         report only\n"
        "  verify                Re-hash every blob, re-check every signature\n"
        "  import <dir>          Import signed runtimes from a directory (air-gapped installs)\n"
        "  budget [size]         Show or set the size budget (default 1GiB)\n");
    return sub.empty() && !a->has("--help") ? kUsage : kOk;
  }
  Error err;
  auto s = Store::open(err);
  if (!s) return report(err, json_out);
  if (sub == "status") {
    auto l = s->lock(false, err);
    if (!l) return report(err, json_out);
    Value v = s->status();
    if (json_out) {
      print_ok(v);
      return kOk;
    }
    std::printf("store:       %s\n", s->home().c_str());
    std::printf("size:        %s of %s budget\n", format_size(static_cast<uint64_t>(v.get("bytes")->as_int().value_or(0))).c_str(),
                format_size(s->budget()).c_str());
    std::printf("blobs:       %lld\n", static_cast<long long>(v.get("blobs")->as_int().value_or(0)));
    std::printf("projects:    %zu\n", v.get("projects")->items().size());
    std::printf("reclaimable: %s\n", format_size(static_cast<uint64_t>(v.get("reclaimable")->as_int().value_or(0))).c_str());
    for (const Value &x : v.get("artifacts")->items())
      std::printf("  %s %s %s %s %s  %s\n", x.get("name")->text().c_str(), x.get("version")->text().c_str(),
                  x.get("target")->text().c_str(), x.get("profile")->text().c_str(), x.get("flavor")->text().c_str(),
                  format_size(static_cast<uint64_t>(x.get("bytes")->as_int().value_or(0))).c_str());
    return kOk;
  }
  if (sub == "gc") {
    GcOptions o;
    if (auto k = a->get("--keep-latest")) {
      char *end = nullptr;
      long n = std::strtol(k->c_str(), &end, 10);
      if (!end || *end || n < 0 || n > 1000) return report({"E_USAGE", "--keep-latest expects 0 to 1000", "", kUsage}, json_out);
      o.keep_latest = static_cast<int>(n);
    }
    if (auto m = a->get("--max-size")) {
      o.max_size = parse_size(*m);
      if (!o.max_size) return report({"E_USAGE", "--max-size expects a size such as 500MiB", "", kUsage}, json_out);
    }
    o.dry_run = a->has("--dry-run");
    auto l = s->lock(true, err);
    if (!l) return report(err, json_out);
    Value v = s->gc(o);
    if (json_out) {
      print_ok(v);
    } else {
      for (const Value &r : v.get("removed")->items())
        std::printf("%s %s %s %s %s %s\n", o.dry_run ? "would remove" : "removed", r.get("name")->text().c_str(),
                    r.get("version")->text().c_str(), r.get("target")->text().c_str(), r.get("profile")->text().c_str(),
                    r.get("flavor")->text().c_str());
      std::printf("%s %s; store %s -> %s\n", o.dry_run ? "would free" : "freed",
                  format_size(static_cast<uint64_t>(v.get("freed")->as_int().value_or(0))).c_str(),
                  format_size(static_cast<uint64_t>(v.get("bytesBefore")->as_int().value_or(0))).c_str(),
                  format_size(static_cast<uint64_t>(v.get("bytesAfter")->as_int().value_or(0))).c_str());
      if (v.get("overBudget")->as_bool())
        std::printf("still over --max-size: the remaining runtimes are locked by registered projects\n");
    }
    return kOk;
  }
  if (sub == "verify") return cache_verify(json_out);
  if (sub == "import") {
    if (a->positional.size() != 2) return report({"E_USAGE", "usage: tureen cache import <dir>", "", kUsage}, json_out);
    Value r = Value::object();
    if (import_dir(*s, a->positional[1], r, err) != kOk) return report(err, json_out);
    if (json_out) print_ok(r);
    else
      for (const Value &x : r.get("imported")->items())
        std::printf("imported %s %s %s %s %s\n", x.get("name")->text().c_str(), x.get("version")->text().c_str(),
                    x.get("target")->text().c_str(), x.get("profile")->text().c_str(), x.get("flavor")->text().c_str());
    return kOk;
  }
  if (sub == "budget") {
    if (a->positional.size() == 2) {
      auto b = parse_size(a->positional[1]);
      if (!b || *b < (1u << 20)) return report({"E_USAGE", "budget expects a size of at least 1MiB", "", kUsage}, json_out);
      auto l = s->lock(true, err);
      if (!l || !s->set_budget(*b, err)) return report(err, json_out);
    }
    Value v = Value::object();
    v.set("budget", Value::number(static_cast<int64_t>(s->budget())));
    v.set("bytes", Value::number(static_cast<int64_t>(s->size())));
    if (json_out) print_ok(v);
    else std::printf("budget %s, used %s\n", format_size(s->budget()).c_str(), format_size(s->size()).c_str());
    return kOk;
  }
  return report({"E_USAGE", "unknown cache command: " + sub, "see `tureen cache --help`", kUsage}, json_out);
}

int clean_main(const std::vector<std::string> &argv) {
  bool json_out = wants_json(argv);
  std::string perr;
  auto a = parse_args(argv, {"--json", "--help"}, {"--project"}, perr);
  if (!a) return report({"E_USAGE", perr, "", kUsage}, json_out);
  if (a->has("--help")) {
    std::printf("Usage: tureen clean [--project <dir>] [--json]\n\n"
                "Removes the project's .tureen/ directory (build staging). The store and dist/ are not touched.\n");
    return kOk;
  }
  Error err;
  auto dir = project_from(*a, err);
  if (!dir) return report(err, json_out);
  std::string target = join_path(*dir, ".tureen");
  uint64_t bytes = 0;
  std::error_code ec;
  if (fs::is_symlink(target, ec)) return report({"E_UNSAFE", ".tureen is a symbolic link; not removing it", "", kFailure}, json_out);
  if (is_dir(target)) {
    for (auto it = fs::recursive_directory_iterator(target, ec); !ec && it != fs::recursive_directory_iterator();
         it.increment(ec))
      if (it->is_regular_file(ec) && !it->is_symlink(ec)) bytes += it->file_size(ec);
    fs::remove_all(target, ec);
    if (ec) return report({"E_IO", "cannot remove " + target + ": " + ec.message(), "", kFailure}, json_out);
  }
  if (json_out) {
    Value v = Value::object();
    v.set("removed", Value::string(target));
    v.set("freed", Value::number(static_cast<int64_t>(bytes)));
    print_ok(v);
  } else {
    std::printf("removed %s (%s)\n", target.c_str(), format_size(bytes).c_str());
  }
  return kOk;
}

}  // namespace tureen::cli::store
