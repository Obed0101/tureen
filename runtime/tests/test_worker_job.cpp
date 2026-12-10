// Check admission before a job can write anything to the store.
#include <cstdio>
#include "worker_job.h"

int main() {
  using namespace tureen::cli::worker;
  const std::string prefix = R"({"protocol":"tureen-worker/1","target":"linux-x64","profile":"","sign":false,"files":[)";
  auto file = [](std::string name, std::string size) {
    return "{\"path\":\"" + name + "\",\"hash\":\"" + std::string(64, '0') + "\",\"size\":" + size + "}";
  };
  auto m = file("manifest", "2");
  auto accepts = [&](const std::string &list) {
    try { parse_job(prefix + list + "]}"); return true; }
    catch (const std::runtime_error &) { return false; }
  };
  if (!accepts(m + "," + file("a/index.html", "0")) || accepts("") || accepts(m + "," + m) ||
      accepts(file("a/index.html", "42")) || accepts(m + "," + file("a/../outside", "1")) ||
      accepts(file("manifest", "1048577")) || accepts(m + "," + file("a/x", "-1")) ||
      accepts(m + "," + file("a/x", "33554432") + "," + file("a/y", "33554432"))) return 1;
  std::puts("worker job admission: 8 cases passed");
  return 0;
}
