// Minimal test harness: CHECK records failures, TEST registers cases.
#pragma once
#include <cstdio>
#include <functional>
#include <string>
#include <vector>

namespace check {
struct Case {
  const char *name;
  std::function<void()> fn;
};
inline std::vector<Case> &cases() {
  static std::vector<Case> c;
  return c;
}
inline int &failures() {
  static int f = 0;
  return f;
}
struct Reg {
  Reg(const char *n, std::function<void()> f) { cases().push_back({n, std::move(f)}); }
};
inline int run_all() {
  for (auto &c : cases()) {
    int before = failures();
    c.fn();
    std::printf("%s %s\n", failures() == before ? "ok  " : "FAIL", c.name);
  }
  std::printf("%zu cases, %d failed checks\n", cases().size(), failures());
  return failures() ? 1 : 0;
}
}  // namespace check

#define TCAT2(a, b) a##b
#define TCAT(a, b) TCAT2(a, b)
#define TEST(name)                                                      \
  static void TCAT(test_, name)();                                      \
  static check::Reg TCAT(reg_, name)(#name, TCAT(test_, name));         \
  static void TCAT(test_, name)()
#define CHECK(cond)                                                                      \
  do {                                                                                   \
    if (!(cond)) {                                                                       \
      check::failures()++;                                                               \
      std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond);      \
    }                                                                                    \
  } while (0)
#define CHECK_EQ(a, b)                                                                              \
  do {                                                                                              \
    auto _a = (a);                                                                                  \
    auto _b = (b);                                                                                  \
    if (!(_a == _b)) {                                                                              \
      check::failures()++;                                                                          \
      std::fprintf(stderr, "%s:%d: CHECK_EQ failed: %s == %s\n", __FILE__, __LINE__, #a, #b);       \
    }                                                                                               \
  } while (0)
#define TEST_MAIN \
  int main() { return check::run_all(); }
