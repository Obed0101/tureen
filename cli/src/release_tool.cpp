// tureen-release: lays out a runtime release for an origin (a directory
// served over HTTPS or imported with `tureen cache import`).
//
//   tureen-release runtime --version 0.5.0 --target linux-x64 --profile minimal
//                  --flavor release --out <dir> [--module app ...] <file>...
//
// Writes <dir>/v<version>/<blake3>[.zst] for each file (zstd level 19 when
// smaller) and the manifest <dir>/v<version>/runtime-<target>-<profile>-
// <flavor>.json. Output is deterministic. Signing is a separate step with
// minisign: `minisign -S -s <key> -m <manifest>` writes <manifest>.minisig.
#include <sys/stat.h>
#include <zstd.h>

#include <cstdio>
#include <filesystem>
#include <fstream>

#include "pack.h"
#include "store.h"

using namespace tureen::cli;

// Scan decoded content: looking for plaintext in a compressed archive misses
// precisely the scripts and configuration that the WebView will receive.
static bool clean_asset(std::string_view content) {
  for (const char *s : {"__tureen_dev", "TUREEN_DEV_TOKEN", "TUREEN_DEV_SOCKET",
                        "-----BEGIN " "PRIVATE KEY", "-----BEGIN " "OPENSSH PRIVATE KEY",
                        "-----BEGIN " "RSA PRIVATE KEY", "-----BEGIN " "EC PRIVATE KEY"})
    if (content.find(s) != std::string_view::npos) return false;
  return true;
}

static bool verify_pack(const std::string &path) {
  std::ifstream input(path, std::ios::binary | std::ios::ate);
  const std::streamoff size = input.tellg();
  if (size < 0 || size > (512ll << 20)) return false;
  std::string bytes(static_cast<size_t>(size), '\0');
  if (!input.seekg(0).read(bytes.data(), size) || input.peek() != std::char_traits<char>::eof()) return false;
  std::string error;
  auto pack = tureen::pack::parse(bytes, error);
  if (!pack || !clean_asset(pack->manifest)) return false;
  uint64_t remaining = 1ull << 30;
  for (const auto &e : pack->entries) {
    if (e.size > remaining || !clean_asset(e.path)) return false;
    remaining -= e.size;
    std::string_view raw = pack->stored(e);
    std::string decoded;
    if (e.encoding == tureen::pack::Encoding::Zstd) {
      decoded.resize(static_cast<size_t>(e.size));
      size_t n = ZSTD_decompress(decoded.data(), decoded.size(), raw.data(), raw.size());
      if (ZSTD_isError(n) || n != e.size) return false;
      raw = decoded;
    }
    if (!clean_asset(raw) || store::blake3_raw(raw) != e.blake3) return false;
  }
  return true;
}

int main(int argc, char **argv) {
  auto args = command_args(argc, argv);
  if (args.size() == 2 && args[0] == "verify-pack") {
    if (verify_pack(args[1])) return kOk;
    std::fputs("invalid release pack, prohibited content or hash mismatch\n", stderr);
    return kVerification;
  }
  if (args.empty() || args[0] != "runtime") {
    std::fprintf(stderr, "usage: tureen-release runtime --version <v> --target <t> --profile <p> --flavor <f> "
                         "--out <dir> [--module <m>]... <file>...\n");
    return kUsage;
  }
  args.erase(args.begin());
  std::vector<std::string> modules;
  for (size_t i = 0; i + 1 < args.size();)
    if (args[i] == "--module") {
      modules.push_back(args[i + 1]);
      args.erase(args.begin() + static_cast<long>(i), args.begin() + static_cast<long>(i) + 2);
    } else {
      i++;
    }
  std::string perr;
  auto a = parse_args(args, {}, {"--version", "--target", "--profile", "--flavor", "--out"}, perr);
  const auto version = a ? a->get("--version") : std::nullopt;
  const auto target = a ? a->get("--target") : std::nullopt;
  const auto output = a ? a->get("--out") : std::nullopt;
  if (!a || a->positional.empty() || !version || !target || !output) {
    std::fprintf(stderr, "tureen-release: %s\n", perr.empty() ? "missing arguments" : perr.c_str());
    return kUsage;
  }
  store::ArtifactId id;
  id.version = *version;
  id.target = *target;
  id.profile = a->get("--profile").value_or("minimal");
  id.flavor = a->get("--flavor").value_or("release");
  if (!id.valid()) {
    std::fprintf(stderr, "tureen-release: invalid artifact identifier\n");
    return kUsage;
  }
  std::string dir = join_path(*output, "v" + id.version);
  std::error_code ec;
  std::filesystem::create_directories(dir, ec);
  std::vector<store::FileRef> files;
  for (const std::string &path : a->positional) {
    auto data = read_file(path, 512u << 20);
    if (!data) {
      std::fprintf(stderr, "tureen-release: cannot read %s\n", path.c_str());
      return kFailure;
    }
    struct stat sb {};
    ::stat(path.c_str(), &sb);
    store::FileRef f;
    f.path = std::filesystem::path(path).filename().string();
    f.blake3 = store::blake3_hex(*data);
    f.size = data->size();
    f.exec = (sb.st_mode & 0111) != 0;
    std::string z(ZSTD_compressBound(data->size()), '\0');
    size_t n = ZSTD_compress(z.data(), z.size(), data->data(), data->size(), 19);
    if (!ZSTD_isError(n) && n < data->size()) {
      z.resize(n);
      f.zstd = n;
      if (!write_file(join_path(dir, f.blake3 + ".zst"), z)) return kFailure;
    } else if (!write_file(join_path(dir, f.blake3), *data)) {
      return kFailure;
    }
    files.push_back(f);
  }
  std::string manifest = store::write_artifact(id, files, modules);
  std::string out = join_path(dir, id.file_stem() + ".json");
  if (!write_file(out, manifest)) return kFailure;
  std::printf("%s\n", out.c_str());
  return kOk;
}
