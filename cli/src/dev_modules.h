// Local static frontend module rollback. Never follow links or modify a
// linked inode in place: replace a regular file below the pinned directory.
#pragma once
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#include <array>
#include <map>
#include "session.h"

namespace tureen::cli {
class DevModules {
  struct File {
    int fd;
    explicit File(int n) : fd(n) {}
    ~File() { if (fd >= 0) ::close(fd); }
    File(const File &) = delete;
  };
  std::map<std::string, std::pair<std::string, std::string>> saved;
 public:
  json::Value run(const std::string &op, const std::string &root, const std::string &directory,
                  const json::Value &args, Error &err) {
    using json::Value;
    auto str = [&](const char *k) { auto v = args.get(k); return v && v->is_string() ? v->text() : std::string(); };
    auto fail = [&](const char *code, const char *message) {
      err = {code, message, "", kFailure}; return Value();
    };
    Value out = Value::object();
    if (op == "state.list") {
      Value list = Value::array();
      for (const auto &s : saved) list.push(Value::string(s.first));
      out.set("checkpoints", std::move(list));
      return out;
    }
    std::string name = str("module"), data, id = str("checkpoint");
    if (op == "state.restore") {
      auto i = saved.find(id);
      if (i == saved.end()) return fail("E_NOT_FOUND", "unknown module checkpoint");
      name = i->second.first;
      data = i->second.second;
    }
    // Limit editing to a JS basename in a static frontend directory directly
    // under the project. In particular this excludes configs in the project root.
    auto simple = [](const std::string &s) {
      return !s.empty() && s.size() <= 160 && s.front() != '.' &&
        s.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789._-") == s.npos;
    };
    if (!simple(directory) || !simple(name) || name.size() <= 3 || name.substr(name.size()-3) != ".js")
      return fail("E_INVALID_ARGUMENT", "expected a JS basename in a direct frontend subdirectory");
    File project(::open(root.c_str(), O_RDONLY|O_DIRECTORY|O_CLOEXEC|O_NOFOLLOW));
    File dir(::openat(project.fd, directory.c_str(), O_RDONLY|O_DIRECTORY|O_CLOEXEC|O_NOFOLLOW));
    File file(::openat(dir.fd, name.c_str(), O_RDONLY|O_CLOEXEC|O_NOFOLLOW|O_NONBLOCK));
    struct stat st{};
    constexpr size_t cap = 256u << 10;
    if (file.fd < 0 || ::fstat(file.fd, &st) || !S_ISREG(st.st_mode) || st.st_size < 0 ||
        static_cast<uint64_t>(st.st_size) > cap)
      return fail("E_INVALID_ARGUMENT", "module must be an existing regular file at most 256 KiB");
    if (op != "state.restore") {
      std::array<char, 4096> buf;
      ssize_t n;
      while ((n = ::read(file.fd, buf.data(), buf.size())) > 0 && data.size() <= cap)
        data.append(buf.data(), static_cast<size_t>(n));
      if (n < 0 || data.size() > cap) return fail("E_IO", "cannot read module");
      if (op == "state.checkpoint") {
        if (saved.size() >= 32) return fail("E_LIMIT", "session checkpoint limit reached");
        id = "cp_" + random_hex(8);
        saved[id] = {name, std::move(data)};
        out.set("checkpoint", Value::string(id));
        return out;
      }
      auto before = str("before"), after = str("after");
      auto pos = data.find(before);
      if (before.empty() || pos == data.npos || data.find(before, pos+1) != data.npos || !args.get("after") ||
          !args.get("after")->is_string() || data.size()-before.size()+after.size() > cap)
        return fail("E_INVALID_ARGUMENT", "expected one exact match and bounded replacement");
      data.replace(pos, before.size(), after);
    }
    std::string tmp = ".tureen-" + random_hex(8);
    File dst(::openat(dir.fd,tmp.c_str(),O_WRONLY|O_CREAT|O_EXCL|O_CLOEXEC,0600));
    if (dst.fd < 0) return fail("E_IO", "cannot stage module");
    size_t off = 0;
    while (off < data.size()) {
      auto n = ::write(dst.fd, &data[off], data.size()-off);
      if (n <= 0) break;
      off += static_cast<size_t>(n);
    }
    if (off != data.size() || ::fchmod(dst.fd, st.st_mode & 0777) || ::renameat(dir.fd,tmp.c_str(),dir.fd,name.c_str())) {
      ::unlinkat(dir.fd,tmp.c_str(),0);
      return fail("E_IO", "cannot replace module");
    }
    out.set("module", Value::string(name));
    return out;
  }
};
}  // namespace tureen::cli
