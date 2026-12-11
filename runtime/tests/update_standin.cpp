// Stand-in for the packaged runtime in test_update_slots: the launcher and
// trial handshake of apps/runtime/main.cpp without a WebView. behavior.txt
// next to the executable says "<ready|fail> <exit status>"; every start
// appends "<directory> <arguments>" to run.log in the installation root.
#include <cstdio>
#include <cstring>
#include <fstream>
#include <string>

#include "update_slots.h"

namespace update = tureen::update;

int main(int argc, char **argv) {
  const auto exe = update::self_exe();
  update::Ready ready;
  const int trial = update::take_trial_args(exe, argc, argv, ready);
  if (trial < 0) return 2;
  if (trial == 0) {
    try {
      const bool version = argc == 2 && std::strcmp(argv[1], "--version") == 0;
      int status = update::launch(exe, argv, !version);
      if (status >= 0) return status;
    } catch (const std::exception &e) {
      std::fprintf(stderr, "tureen: invalid update state: %s\n", e.what());
      return 2;
    }
  }
  {
    std::ofstream log(update::root(exe.parent_path()) / "run.log", std::ios::app | std::ios::binary);
    log << exe.parent_path().filename().string() << (trial ? " trial" : "");
    for (int i = 1; i < argc; ++i) log << ' ' << argv[i];
    log << '\n';
  }
  std::ifstream in(exe.parent_path() / "behavior.txt");
  std::string mode;
  int status = 1;
  if (!(in >> mode >> status)) return 3;
  if (trial && mode == "ready" && !update::signal_ready(ready)) return 2;
  return status;
}
