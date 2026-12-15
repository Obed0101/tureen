// Global store of verified runtimes (specs/core/RUNTIME_DISTRIBUTION.md):
// content-addressed blobs (BLAKE3), signed manifests in an index, the
// registered projects that act as GC roots, the size budget, downloads
// and the project lockfile (tureen.lock).
//
// $TUREEN_HOME (default: $XDG_CACHE_HOME/tureen, ~/.cache/tureen, or
// ~/Library/Caches/tureen on macOS)
//   store/b3/<2 hex>/<blake3>   read-only blobs
//   index/<name>/<version>/<target>/<profile>/<flavor>.json (+ .minisig)
//   projects.json               registered project roots
//   config.json                 {"maxSize": bytes}
//   lock                        flock: shared to read, exclusive to change
//   tmp/                        partial downloads, cleaned by GC
//
// POSIX only (the dist features need OpenSSL and zlib; see CMakeLists).
#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "common.h"
#include "json.h"

namespace tureen::cli::store {

std::string blake3_raw(std::string_view data);
std::string blake3_hex(std::string_view data);

struct FileRef {
  std::string path, blake3;  // blake3: lowercase hex of the original bytes
  uint64_t size = 0;
  bool exec = false;
  uint64_t zstd = 0;  // size of the zstd download; 0 when served as is
};

struct ArtifactId {
  std::string name = "runtime", version, target, profile = "minimal", flavor = "release";
  std::string label() const;  // runtime 0.5.0 linux-x64 minimal release
  std::string file_stem() const;  // runtime-linux-x64-minimal-release
  bool operator==(const ArtifactId &o) const;
  bool valid() const;
};

struct Artifact {
  ArtifactId id;
  std::vector<FileRef> files;
  std::vector<std::string> modules;
  std::string raw;   // manifest bytes as signed
  std::string hash;  // blake3 hex of raw
  const FileRef *file(std::string_view path) const;
};

std::optional<Artifact> parse_artifact(std::string_view raw, std::string &error);
// Deterministic manifest text (used by tureen-release).
std::string write_artifact(const ArtifactId &id, const std::vector<FileRef> &files,
                           const std::vector<std::string> &modules);

std::string host_target();  // linux-x64, linux-arm64, windows-x64, macos-arm64, ...
bool valid_target(std::string_view t);
bool valid_version(std::string_view v);
int compare_versions(std::string_view a, std::string_view b);
std::optional<uint64_t> parse_size(std::string_view s);
std::string format_size(uint64_t bytes);

class Lock {
 public:
  Lock() = default;
  Lock(Lock &&o) noexcept : fd_(o.fd_) { o.fd_ = -1; }
  Lock &operator=(Lock &&o) noexcept;
  ~Lock();
  static std::optional<Lock> take(const std::string &path, bool exclusive, Error &err);

 private:
  int fd_ = -1;
};

struct GcOptions {
  int keep_latest = 1;
  std::optional<uint64_t> max_size;
  bool dry_run = false;
  // Kept like project roots (the automatic GC after a download protects
  // the release it just fetched).
  std::vector<ArtifactId> protect;
};

class Store {
 public:
  // Creates the directories (mode 0700 for the home) on first use.
  static std::optional<Store> open(Error &err);
  const std::string &home() const { return home_; }

  std::optional<Lock> lock(bool exclusive, Error &err) const;
  std::string blob_path(const std::string &hash) const;
  bool has_blob(const std::string &hash) const;
  // Verifies size and hash, writes through tmp/ and renames. `data` is the
  // original (decompressed) content.
  bool put_blob(const FileRef &f, const std::string &data, Error &err) const;
  // Copies (reflink when the file system can) a verified blob to `dest`.
  bool materialize(const FileRef &f, const std::string &dest, Error &err) const;

  std::string index_path(const ArtifactId &id) const;
  std::optional<Artifact> load(const ArtifactId &id) const;
  bool save(const Artifact &a, const std::string &signature, Error &err) const;
  std::vector<Artifact> list() const;
  bool complete(const Artifact &a) const;  // every blob present

  std::vector<std::string> projects() const;
  void register_project(const std::string &root) const;
  uint64_t budget() const;
  bool set_budget(uint64_t bytes, Error &err) const;

  uint64_t size() const;  // bytes under store/ and index/
  json::Value status() const;
  // Caller holds the exclusive lock.
  json::Value gc(const GcOptions &o) const;
  json::Value verify(bool &all_ok) const;

 private:
  std::string home_;
};

// Where downloads come from: --origin, $TUREEN_RELEASE_ORIGIN or the origin
// compiled into this build. An https:// URL or a local directory with the
// same layout: <origin>/v<version>/<stem>.json, .json.minisig and the blobs
// as <blake3> or <blake3>.zst.
std::optional<std::string> resolve_origin(const Args &a, Error &err);

// Returns a complete artifact from the store, downloading and verifying it
// when missing (unless offline). Takes the store lock itself. When `origin`
// is empty, `err` should hold the error from resolve_origin.
std::optional<Artifact> ensure(const Store &s, const ArtifactId &id, const std::optional<std::string> &origin,
                               bool offline, Error &err, json::Value *report = nullptr);
// Imports every signed manifest found in an origin directory.
int import_dir(const Store &s, const std::string &dir, json::Value &report, Error &err);

// tureen.lock (version 2; version 1 runtime-only locks remain readable)
struct LockEntry {
  ArtifactId id;
  std::string manifest;  // blake3 hex of the signed manifest
};
struct PluginFilePin {
  std::string path;    // package-relative, '/' separated
  std::string target;  // empty for the ops file, target name for binaries
  uint64_t size = 0;
  std::string blake3;  // lowercase hex of the file bytes
};
struct PluginLockEntry {
  std::string name, version;
  int abi = 0;
  std::string manifest;  // lowercase hex BLAKE3 of tureen-plugin.json
  std::vector<PluginFilePin> files;
};
struct Lockfile {
  int version = 1;
  std::vector<LockEntry> runtimes;
  std::vector<PluginLockEntry> plugins;
};
std::optional<Lockfile> parse_lockfile_full(std::string_view raw, Error &err);
std::optional<Lockfile> read_lockfile_full(const std::string &project, Error &err);
bool write_lockfile_full(const std::string &project, const Lockfile &lock, Error &err);
std::optional<std::vector<LockEntry>> parse_lockfile(std::string_view raw, Error &err);
std::optional<std::vector<LockEntry>> read_lockfile(const std::string &project, Error &err);
bool write_lockfile(const std::string &project, std::vector<LockEntry> entries, Error &err);
// Records `a` in the project's lockfile (replacing the entry for the same
// name, target and flavor) and registers the project as a GC root.
bool lock_artifact(const Store &s, const std::string &project, const Artifact &a, Error &err, bool persistent = true);
// The id to use for `target`/`flavor` in this project: the lockfile entry,
// or the CLI's own version with the default profile.
ArtifactId resolve_id(const std::vector<LockEntry> &lock, const std::string &name, const std::string &target,
                      const std::string &flavor, std::optional<std::string> version,
                      std::optional<std::string> profile, const LockEntry **locked);

// The dev runtime for the host from the store: the project's locked version,
// else the newest one. Registers and locks the project when given.
std::optional<std::string> dev_runtime_from_store(const std::string *project);

// Commands.
int runtime_main(const std::vector<std::string> &args);
int cache_main(const std::vector<std::string> &args);
int clean_main(const std::vector<std::string> &args);

}  // namespace tureen::cli::store
