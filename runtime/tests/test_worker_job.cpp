// Check admission before a job can write anything to the store.
#include <cstdio>
#include "worker_job.h"
#include "../src/safety/certificate_time.h"
#include <memory>

int main() {
  using namespace tureen::cli::worker;
  using tureen::safety::certificate_current;
  std::unique_ptr<X509, decltype(&X509_free)> cert(X509_new(), X509_free);
  constexpr std::time_t start = 1700000000;
  if (!cert || certificate_current(nullptr, start) || certificate_current(cert.get(), start)) return 1;
  if (!ASN1_TIME_set(X509_getm_notAfter(cert.get()), start + 60) || certificate_current(cert.get(), start)) return 1;
  if (!ASN1_TIME_set(X509_getm_notBefore(cert.get()), start)) return 1;
  if (certificate_current(cert.get(), start - 1) || !certificate_current(cert.get(), start) ||
      !certificate_current(cert.get(), start + 59) || certificate_current(cert.get(), start + 60)) return 1;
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
