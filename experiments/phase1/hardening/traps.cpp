// Hardening check: one memory or arithmetic bug per case. A hardened build
// should stop the process; an unhardened build may print "continued".
// Usage: traps <case> <n>. The index or amount comes from the command line so
// the compiler cannot fold it.
#include <climits>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <string_view>
#include <vector>

int main(int argc, char **argv) {
  if (argc < 3) return 2;
  std::string_view c = argv[1];
  long n = std::strtol(argv[2], nullptr, 10);
  volatile long sink = 0;
  if (c == "vector") {  // off-by-one read past std::vector (n = 4)
    std::vector<int> v(4, 1);
    sink = v[n];
  } else if (c == "string_view") {  // read past std::string_view (n = 4)
    std::string_view s = "abcd";
    sink = s[n];
  } else if (c == "array") {  // read past a C array (n = 4)
    int a[4] = {1, 2, 3, 4};
    sink = a[n];
  } else if (c == "signed_add") {  // INT_MAX - 1 + n (n = 5)
    int x = INT_MAX - 1;
    x += static_cast<int>(n);
    sink = x;
  } else if (c == "unsigned_add") {  // UINT_MAX - 1 + n (n = 5); defined wraparound in C++
    unsigned x = UINT_MAX - 1;
    x += static_cast<unsigned>(n);
    sink = x;
  } else if (c == "shift") {  // 1 << n (n = 40)
    int x = 1;
    x <<= static_cast<int>(n);
    sink = x;
  } else if (c == "memcpy") {  // copy n bytes into an 8-byte stack buffer (n = 32)
    char buf[8];
    std::string src(64, 'x');
    std::memcpy(buf, src.data(), static_cast<size_t>(n));
    sink = buf[0];
  } else {
    return 2;
  }
  std::printf("continued: %ld\n", static_cast<long>(sink));
  std::fflush(stdout);  // keep the line if a check stops the process at return
  return 0;
}
