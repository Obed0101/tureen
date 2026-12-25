// `tureen publish`: turns a `tureen build` artifact into a signed update
// for the updater module (runtime/src/modules/updater_module.cpp) and lays
// it out for any static file host:
//
//   <out>/<manifest>             the update manifest (JSON)
//   <out>/<manifest>.minisig     its minisign signature
//   <out>/<target>/<version>/<file>
//
// <manifest> is the last path segment of modules.updater.endpoint with
// "{target}" replaced. Signing runs the minisign tool; the signature is then
// checked against modules.updater.pubkeys with cli/src/minisign.cpp
// (OpenSSL). No cryptography is implemented here.
#include "publish.h"
#include "../../runtime/src/safety/unsafe.h"

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>
#endif
#include <zlib.h>

#include <algorithm>
#include <cerrno>
#include <cstring>
#include <filesystem>
#include <map>
#include <string_view>

#include "manifest.h"
#include "minisign.h"
#include "pack.h"
#include "store.h"
#include "ui.h"

#if !defined(_WIN32)
extern char **environ;
#endif

namespace tureen::cli {

using json::Value;
namespace fs = std::filesystem;

namespace {

constexpr size_t kMaxFile = 512u << 20;  // as the updater
constexpr size_t kMaxFiles = 64;
constexpr size_t kMaxArchive = 1u << 30;

const char *kHelp =
    "Usage: tureen publish <artifact> --key <minisign secret key> [options] [--json]\n\n"
    "Makes a signed update from a `tureen build` artifact (tar.gz, zip or zipped .app) or from\n"
    "an extracted package directory, for apps that use modules.updater. Upload the output\n"
    "directory to the location of modules.updater.endpoint.\n\n"
    "  --key <file>        minisign secret key (minisign asks for its password, if any)\n"
    "  --out <dir>         output directory (default: updates/ next to the artifact)\n"
    "  --notes <text>      release notes shown by updater.check\n"
    "  --target <t>        target when the artifact name does not say it\n"
    "  --minisign <path>   minisign executable (default: minisign on PATH)\n"
    "  --no-sign           write the manifest only; sign <manifest> with minisign yourself\n";

// ---- reading packages ----

using Files = std::map<std::string, std::string>;  // archive path -> contents

Bytef *zlib_bytes(std::string &buffer, size_t offset = 0) {
  // SAFETY: zlib uses unsigned bytes. The caller bounds offset and length
  // within the mutable string and keeps its storage stable during each call.
  TUREEN_UNSAFE_BEGIN("zlib byte buffer");
  return reinterpret_cast<Bytef *>(&buffer[offset]);
  TUREEN_UNSAFE_END();
}

std::optional<std::string> gunzip(std::string &in, std::string &error) {
  z_stream z{};
  if (inflateInit2(&z, 16 + MAX_WBITS) != Z_OK) {
    error = "zlib init failed";
    return std::nullopt;
  }
  std::string out;
  z.next_in = zlib_bytes(in);
  z.avail_in = static_cast<uInt>(in.size());
  int rc = Z_OK;
  while (rc == Z_OK) {
    if (out.size() >= kMaxArchive) break;
    size_t have = out.size();
    out.resize(have + (1u << 20));
    z.next_out = zlib_bytes(out, have);
    z.avail_out = 1u << 20;
    rc = inflate(&z, Z_NO_FLUSH);
    out.resize(have + (1u << 20) - z.avail_out);
  }
  inflateEnd(&z);
  if (rc != Z_STREAM_END) {
    error = out.size() >= kMaxArchive ? "archive larger than 1 GiB" : "corrupt gzip data";
    return std::nullopt;
  }
  return out;
}

uint64_t octal_field(std::string_view field) {
  uint64_t v = 0;
  for (char c : field) {
    if (!c) break;
    if (c == ' ') continue;
    if (c < '0' || c > '7') return UINT64_MAX;
    v = v * 8 + static_cast<uint64_t>(c - '0');
  }
  return v;
}

bool read_tar(const std::string &tar, Files &files, std::string &error) {
  for (size_t pos = 0; pos + 512 <= tar.size();) {
    auto h = std::string_view(tar).substr(pos, 512);
    if (h.find_first_not_of('\0') == h.npos) return true;
    auto text = [](std::string_view field) {
      return std::string(field.substr(0, field.find('\0')));
    };
    std::string name = text(h.substr(0, 100)), prefix = text(h.substr(345, 155));
    if (!prefix.empty()) name = prefix + "/" + name;
    uint64_t size = octal_field(h.substr(124, 12));
    char type = h[156];
    if (size == UINT64_MAX || size > kMaxFile || pos + 512 + size > tar.size()) {
      error = "corrupt tar entry " + name;
      return false;
    }
    if (type == '0' || type == '\0') files[name] = tar.substr(pos + 512, static_cast<size_t>(size));
    else if (type != '5') {
      error = "the archive holds a link or special file: " + name;
      return false;
    }
    pos += 512 + static_cast<size_t>((size + 511) / 512 * 512);
  }
  return true;
}

uint32_t u16(const std::string &s, size_t at) {
  return static_cast<uint8_t>(s[at]) | static_cast<uint32_t>(static_cast<uint8_t>(s[at + 1])) << 8;
}
uint32_t u32(const std::string &s, size_t at) { return u16(s, at) | u16(s, at + 2) << 16; }

bool read_zip(std::string &zip, Files &files, std::string &error) {
  error = "not a zip archive";
  if (zip.size() < 22) return false;
  size_t eocd = std::string::npos;
  for (size_t i = zip.size() - 22 + 1; i > 0;) {
    --i;
    if (zip.size() - i > 65557) break;
    if (u32(zip, i) == 0x06054b50) {
      eocd = i;
      break;
    }
  }
  if (eocd == std::string::npos) return false;
  size_t count = u16(zip, eocd + 10), pos = u32(zip, eocd + 16);
  for (size_t n = 0; n < count; ++n) {
    if (pos > zip.size() || zip.size() - pos < 46 || u32(zip, pos) != 0x02014b50) return false;
    uint32_t method = u16(zip, pos + 10), crc = u32(zip, pos + 16), csize = u32(zip, pos + 20),
             usize = u32(zip, pos + 24), nlen = u16(zip, pos + 28), xlen = u16(zip, pos + 30),
             clen = u16(zip, pos + 32), mode = u32(zip, pos + 38) >> 16;
    const size_t local = u32(zip, pos + 42);
    if (nlen + xlen + clen > zip.size() - pos - 46) return false;
    std::string name = zip.substr(pos + 46, nlen);
    pos += 46 + nlen + xlen + clen;
    if (!name.empty() && name.back() == '/') continue;
    if ((mode & 0170000) == 0120000) {
      error = "the archive holds a symbolic link: " + name;
      return false;
    }
    if (local > zip.size() || zip.size() - local < 30 || u32(zip, local) != 0x04034b50) return false;
    const size_t metadata = u16(zip, local + 26) + u16(zip, local + 28);
    if (metadata > zip.size() - local - 30) return false;
    const size_t data = local + 30 + metadata;
    if (csize > zip.size() - data || usize > kMaxFile) return false;
    std::string out;
    if (method == 0 && csize == usize) {
      out = zip.substr(data, csize);
    } else if (method == 8) {
      out.resize(usize);
      z_stream z{};
      if (inflateInit2(&z, -MAX_WBITS) != Z_OK) return false;
      z.next_in = zlib_bytes(zip, data);
      z.avail_in = csize;
      z.next_out = zlib_bytes(out);
      z.avail_out = usize;
      int rc = inflate(&z, Z_FINISH);
      bool ok = rc == Z_STREAM_END && z.total_out == usize;
      inflateEnd(&z);
      if (!ok) {
        error = "corrupt zip entry " + name;
        return false;
      }
    } else {
      error = "unsupported zip compression in " + name;
      return false;
    }
    if (static_cast<uint32_t>(crc32(0, zlib_bytes(out), static_cast<uInt>(out.size()))) != crc) {
      error = "CRC mismatch in " + name;
      return false;
    }
    files[name] = std::move(out);
  }
  error.clear();
  return true;
}

bool read_dir(const fs::path &dir, Files &files, std::string &error) {
  std::error_code ec;
  const fs::path top = dir.filename();
  for (auto it = fs::recursive_directory_iterator(dir, ec); !ec && it != fs::recursive_directory_iterator();
       it.increment(ec)) {
    std::error_code e2;
    std::string rel = (top / it->path().lexically_relative(dir)).generic_string();
    if (it->is_symlink(e2)) {
      error = "symbolic links are not published: " + rel;
      return false;
    }
    if (!it->is_regular_file(e2)) continue;
    auto data = read_file(it->path().string(), kMaxFile);
    if (!data) {
      error = "cannot read " + rel + " (or larger than 512 MiB)";
      return false;
    }
    files[rel] = std::move(*data);
  }
  if (ec) error = "cannot read " + dir.string() + ": " + ec.message();
  return !ec;
}

bool update_name(const std::string &n) {
  if (n.empty() || n.size() > 255 || n[0] == '.') return false;
  return std::all_of(n.begin(), n.end(), [](char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '.' || c == '-' ||
           c == '_';
  });
}

// The package's files as the updater installs them: the files of the top
// directory, or of an .app bundle's Contents/MacOS, Contents/Resources and
// Contents/Info.plist (an update slot holds them side by side).
bool flatten(const Files &all, Files &out, std::vector<std::string> &ignored, std::string &error) {
  std::string top;
  for (const auto &f : all) {
    std::string first = f.first.substr(0, f.first.find('/'));
    if (first == f.first || (!top.empty() && first != top)) {
      error = "expected one top-level directory, as `tureen build` writes it";
      return false;
    }
    top = first;
  }
  const bool bundle = top.size() > 4 && top.compare(top.size() - 4, 4, ".app") == 0;
  for (const auto &f : all) {
    std::string rel = f.first.substr(top.size() + 1), name;
    if (!bundle) {
      name = rel;
    } else if (rel == "Contents/Info.plist") {
      name = "Info.plist";
    } else if (rel.rfind("Contents/MacOS/", 0) == 0 || rel.rfind("Contents/Resources/", 0) == 0) {
      name = rel.substr(rel.find('/', 9) + 1);
    } else {
      ignored.push_back(f.first);  // for example Contents/_CodeSignature
      continue;
    }
    if (name.find('/') != std::string::npos) {
      error = "updates need a flat package; " + f.first + " is in a subdirectory";
      return false;
    }
    if (!update_name(name)) {
      error = "file name not allowed in an update: " + name;
      return false;
    }
    if (!out.emplace(name, f.second).second) {
      error = "two files are named " + name;
      return false;
    }
  }
  if (out.empty() || out.size() > kMaxFiles) {
    error = "an update holds 1 to 64 files";
    return false;
  }
  return true;
}

// Runs argv with the terminal's stdin (minisign may ask for a password) and
// stdout sent to stderr, so that --json output stays clean.
int run_tool(const std::vector<std::string> &argv) {
#if defined(_WIN32)
  std::string line;
  for (const auto &a : argv) {
    std::string q = "\"";
    for (char c : a) q += c == '"' ? std::string("\\\"") : std::string(1, c);
    line += (line.empty() ? "" : " ") + q + "\"";
  }
  STARTUPINFOA si{};
  si.cb = sizeof si;
  si.dwFlags = STARTF_USESTDHANDLES;
  si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
  si.hStdOutput = GetStdHandle(STD_ERROR_HANDLE);
  si.hStdError = GetStdHandle(STD_ERROR_HANDLE);
  PROCESS_INFORMATION pi{};
  std::string app = argv[0];
  if (app.find_first_of("/\\") == std::string::npos)
    if (auto found = which(app)) app = *found;
  if (!CreateProcessA(app.c_str(), line.data(), nullptr, nullptr, TRUE, 0, nullptr, nullptr, &si, &pi)) return -1;
  WaitForSingleObject(pi.hProcess, INFINITE);
  DWORD code = 1;
  GetExitCodeProcess(pi.hProcess, &code);
  CloseHandle(pi.hThread);
  CloseHandle(pi.hProcess);
  return static_cast<int>(code);
#else
  std::vector<std::string> copy = argv;
  std::vector<char *> av;
  for (auto &s : copy) av.push_back(s.data());
  av.push_back(nullptr);
  posix_spawn_file_actions_t fa;
  posix_spawn_file_actions_init(&fa);
  posix_spawn_file_actions_adddup2(&fa, 2, 1);
  pid_t pid = 0;
  int rc = posix_spawnp(&pid, av[0], &fa, nullptr, av.data(), environ);
  posix_spawn_file_actions_destroy(&fa);
  if (rc != 0) return -1;
  int status = 0;
  while (waitpid(pid, &status, 0) < 0)
    if (errno != EINTR) return -1;
  return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
#endif
}

std::string target_from_name(const std::string &file) {
  for (const char *ext : {".tar.gz", ".zip"}) {
    size_t n = std::strlen(ext);
    if (file.size() <= n || file.compare(file.size() - n, n, ext) != 0) continue;
    std::string stem = file.substr(0, file.size() - n);
    for (const char *t : {"linux-x64", "linux-arm64", "windows-x64", "windows-arm64", "macos-arm64", "macos-x64"}) {
      std::string suffix = std::string("-") + t;
      if (stem.size() > suffix.size() && stem.compare(stem.size() - suffix.size(), suffix.size(), suffix) == 0)
        return t;
    }
  }
  return {};
}

bool write_atomic(const fs::path &path, const std::string &data) {
  fs::path tmp = path;
  tmp += ".tmp";
  return write_file(tmp.string(), data) && replace_file(tmp.string(), path.string());
}

}  // namespace

int publish_main(const std::vector<std::string> &argv) {
  bool json_out = false;
  for (const auto &x : argv) json_out = json_out || x == "--json";
  std::string perr;
  auto a = parse_args(argv, {"--json", "--help", "--no-sign"},
                      {"--key", "--out", "--notes", "--target", "--minisign"}, perr);
  if (!a) return report({"E_USAGE", perr, "", kUsage}, json_out);
  if (a->has("--help")) {
    std::printf("%s", kHelp);
    return kOk;
  }
  if (a->positional.size() != 1)
    return report({"E_USAGE", "expected one artifact (the output of `tureen build`)", "", kUsage}, json_out);
  const auto signing_key = a->get("--key");
  const bool sign = !a->has("--no-sign");
  if (!signing_key && sign)
    return report({"E_USAGE", "--key is required (or --no-sign to sign the manifest yourself)",
                   "create a key pair with `minisign -G` and put the public key in modules.updater.pubkeys",
                   kUsage},
                  json_out);
  const fs::path input = fs::absolute(fs::u8path(a->positional[0]));
  std::error_code ec;

  // 1. Package files.
  Files all;
  std::string error;
  bool read_ok = false;
  if (fs::is_directory(input, ec)) {
    read_ok = read_dir(input, all, error);
  } else {
    auto raw = read_file(input.string(), kMaxArchive);
    if (!raw) return report({"E_NOT_FOUND", "cannot read " + input.string() + " (or larger than 1 GiB)", "", kUsage}, json_out);
    if (raw->size() > 2 && static_cast<uint8_t>((*raw)[0]) == 0x1f && static_cast<uint8_t>((*raw)[1]) == 0x8b) {
      auto tar = gunzip(*raw, error);
      read_ok = tar && read_tar(*tar, all, error);
    } else {
      read_ok = read_zip(*raw, all, error);
    }
  }
  if (!read_ok)
    return report({"E_PACKAGE", error, "publish the tar.gz or zip that `tureen build` wrote", kFailure}, json_out);
  Files files;
  std::vector<std::string> ignored;
  if (!flatten(all, files, ignored, error)) return report({"E_PACKAGE", error, "", kFailure}, json_out);

  // 2. App identity and updater settings from the asset pack.
  const std::string *pack_bytes = nullptr;
  for (const auto &f : files)
    if (f.first.size() > 5 && f.first.compare(f.first.size() - 5, 5, ".tpak") == 0) {
      if (pack_bytes) return report({"E_PACKAGE", "more than one asset pack (.tpak)", "", kFailure}, json_out);
      pack_bytes = &f.second;
    }
  if (!pack_bytes) return report({"E_PACKAGE", "no asset pack (.tpak) in the package", "", kFailure}, json_out);
  auto pack = pack::parse(*pack_bytes, error);
  auto m = pack ? parse_manifest(pack->manifest, error) : std::nullopt;
  if (!m) return report({"E_PACKAGE", "asset pack: " + error, "", kFailure}, json_out);
  const Value *upd = m->modules.is_object() ? m->modules.get("updater") : nullptr;
  const Value *endpoint_v = upd && upd->is_object() ? upd->get("endpoint") : nullptr;
  const Value *keys_v = upd && upd->is_object() ? upd->get("pubkeys") : nullptr;
  if (!endpoint_v || !endpoint_v->is_string() || !keys_v || !keys_v->is_array())
    return report({"E_CONFIG", "this build has no modules.updater.endpoint and pubkeys in tureen.json",
                   "add them (see docs/guides/updates.md), rebuild and ship that build first", kConfig},
                  json_out);
  std::vector<minisign::PublicKey> keys;
  for (const auto &k : keys_v->items())
    if (auto pk = k.is_string() ? minisign::parse_public_key(k.text()) : std::nullopt) keys.push_back(*pk);
  std::string target = a->get("--target").value_or(target_from_name(input.filename().string()));
  if (!store::valid_target(target))
    return report({"E_USAGE", target.empty() ? "cannot tell the target from the artifact name" : "unknown target " + target,
                   "pass --target, for example --target linux-x64", kUsage},
                  json_out);
  std::string endpoint = endpoint_v->text();
  for (size_t at = endpoint.find("{target}"); at != std::string::npos; at = endpoint.find("{target}", at))
    endpoint.replace(at, 8, target);
  std::string manifest_name = endpoint.substr(0, endpoint.find_first_of("?#"));
  manifest_name = manifest_name.substr(manifest_name.rfind('/') + 1);
  if (!update_name(manifest_name))
    return report({"E_CONFIG", "modules.updater.endpoint must end with a file name, for example .../{target}.json", "",
                   kConfig}, json_out);
  const std::string &version = m->app.version;
  if (!update_name(version))
    return report({"E_CONFIG", "app.version cannot be used as a directory name", "", kConfig}, json_out);

  // 3. Files and manifest.
  const auto output = a->get("--out");
  const fs::path out = output ? fs::absolute(fs::u8path(*output)) : input.parent_path() / "updates";
  const std::string rel_dir = target + "/" + version + "/";
  fs::create_directories(out / target / version, ec);
  if (ec) return report({"E_IO", "cannot create " + (out / target / version).string(), "", kFailure}, json_out);
  Value list = Value::array();
  uint64_t total = 0;
  for (const auto &f : files) {
    if (!write_atomic(out / target / version / f.first, f.second))
      return report({"E_IO", "cannot write " + rel_dir + f.first, "", kFailure}, json_out);
    Value e = Value::object();
    e.set("path", Value::string(f.first));
    e.set("size", Value::number(static_cast<int64_t>(f.second.size())));
    e.set("blake3", Value::string(store::blake3_hex(f.second)));
    e.set("url", Value::string(rel_dir + f.first));
    list.push(std::move(e));
    total += f.second.size();
  }
  Value manifest = Value::object();
  manifest.set("name", Value::string(m->app.id));
  manifest.set("version", Value::string(version));
  manifest.set("target", Value::string(target));
  manifest.set("notes", Value::string(a->get("--notes").value_or("")));
  manifest.set("files", list);
  const std::string manifest_text = json::write(manifest) + "\n";
  const fs::path manifest_path = out / manifest_name, sig_path = out / (manifest_name + ".minisig");
  fs::remove(sig_path, ec);  // never leave an old signature next to a new manifest
  if (!write_atomic(manifest_path, manifest_text))
    return report({"E_IO", "cannot write " + manifest_path.string(), "", kFailure}, json_out);

  // 4. Signature, checked with the keys the installed app trusts.
  bool signed_ok = false;
  if (sign && signing_key) {
    std::string tool = a->get("--minisign").value_or("minisign");
    if (tool.find_first_of("/\\") == std::string::npos && !which(tool))
      return report({"E_PACKAGE_TOOL", "minisign is not installed", "install minisign or pass --minisign <path>",
                     kEnvironment}, json_out);
    if (!json_out) ui::step(1, 1, "signing " + manifest_name + " with minisign");
    int rc = run_tool({tool, "-S", "-s", *signing_key, "-m", manifest_path.string(), "-t",
                       "tureen update " + m->app.id + " " + version + " " + target});
    if (rc != 0)
      return report({"E_SIGN_FAILED", "minisign failed (exit " + std::to_string(rc) + ")", "", kFailure}, json_out);
    auto sig = read_file(sig_path.string(), 4096);
    // minisign 2.0 writes <file>.minisig2 in a format the runtime does not verify.
    const fs::path sig2 = out / (manifest_name + ".minisig2");
    if (!sig && fs::exists(sig2, ec)) {
      fs::remove(sig2, ec);
      return report({"E_SIGN_FAILED", "minisign 2.0 signatures are not supported; Tureen verifies the minisign 0.x format",
                     "sign with minisign 0.12 (or earlier) and a key pair it created", kFailure},
                    json_out);
    }
    minisign::Result v = sig ? minisign::verify(manifest_text, *sig, keys) : minisign::Result{};
    if (!v.ok) {
      fs::remove(sig_path, ec);
      return report({"E_VERIFICATION",
                     "the signature does not verify with modules.updater.pubkeys of this build" +
                         (v.error.empty() ? std::string() : ": " + v.error),
                     "sign with the secret key that matches a key in modules.updater.pubkeys", kVerification},
                    json_out);
    }
    signed_ok = true;
  }

  if (json_out) {
    Value v = Value::object();
    v.set("dir", Value::string(out.u8string()));
    v.set("manifest", Value::string(manifest_path.u8string()));
    v.set("signature", Value::string(signed_ok ? sig_path.u8string() : ""));
    v.set("signed", Value::boolean(signed_ok));
    v.set("endpoint", Value::string(endpoint));
    v.set("app", Value::string(m->app.id));
    v.set("version", Value::string(version));
    v.set("target", Value::string(target));
    v.set("bytes", Value::number(static_cast<int64_t>(total)));
    v.set("files", list);
    Value ign = Value::array();
    for (const auto &i : ignored) ign.push(Value::string(i));
    v.set("ignored", ign);
    print_ok(v);
  } else {
    std::printf("%s %s for %s: %zu files, %s\n", m->app.id.c_str(), version.c_str(), target.c_str(), files.size(),
                store::format_size(total).c_str());
    for (const auto &i : ignored) std::printf("  not in the update: %s\n", i.c_str());
    if (signed_ok)
      std::printf("signed %s\n", sig_path.u8string().c_str());
    else
      std::printf("not signed: run `minisign -S -s <key> -m %s`\n", manifest_path.u8string().c_str());
    std::printf("upload %s so that %s serves %s\n", out.u8string().c_str(), endpoint.c_str(), manifest_name.c_str());
  }
  return kOk;
}

}  // namespace tureen::cli
