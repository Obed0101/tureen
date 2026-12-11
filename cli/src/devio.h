// Local I/O for the dev loop: the session endpoint, child processes and a
// poll loop over both (specs/core/IPC.md#local-dev-transport).
//
// POSIX: the endpoint is a Unix socket in a 0700 directory and handles are
// file descriptors.
// Windows: the endpoint is a named pipe whose DACL grants access only to
// the current user, created with FILE_FLAG_FIRST_PIPE_INSTANCE and
// PIPE_REJECT_REMOTE_CLIENTS; clients connect at identification level and
// check the server process id. Handles are small integers from a table;
// a thread per readable handle turns blocking reads into poll events.
// Neither listens on TCP.
#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace tureen::cli::dio {

using Pid = int64_t;  // <= 0: no process

// > 0: bytes read; 0: end of stream or error; -1: nothing available yet.
long read(int h, char *buf, size_t n);
// Blocks until written; gives up after 5 s without progress.
bool write_all(int h, std::string_view s);
void close(int h);

struct PollItem {
  int h = -1;
  bool ready = false;  // readable, end of stream or error
};
// Waits up to timeout_ms for any item. Returns the number of ready items,
// 0 on timeout or interruption, -1 on error.
int poll(std::vector<PollItem> &items, int timeout_ms);

// The session endpoint of `id` in the session directory `dir`.
std::string endpoint(const std::string &dir, const std::string &id);
// Creates the endpoint. Returns a handle that polls ready when a client is
// waiting, or -1 with `error`.
int listen(const std::string &endpoint, std::string &error);
int accept(int listener);  // -1 when no client is waiting
// Connects to an endpoint. On Windows, refuses a pipe served by another
// process than `server_pid` (when > 0).
int connect(const std::string &endpoint, Pid server_pid, std::string &error);
void remove_endpoint(const std::string &endpoint);

// Starts argv[0] (an absolute path) with stdin from the null device and
// stdout and stderr into a pipe returned in `out`. `group`: the child and
// its descendants can be stopped together (a POSIX session, a Windows job).
Pid spawn(const std::vector<std::string> &argv, const std::string &cwd,
          const std::vector<std::pair<std::string, std::string>> &env, bool group, int &out);
// Non-blocking. True once the process exited; `code` is its exit status
// (128 + signal on POSIX) and the process is released.
bool reap(Pid pid, int &code);
// Asks the process (and its group) to stop; `force` kills it.
void terminate(Pid pid, bool group, bool force);
bool alive(Pid pid);
Pid self();
Pid parent();
void sleep_ms(int ms);

// Loopback TCP helpers for the dev server (Vite), which listens on
// 127.0.0.1 by itself. The session never listens on TCP.
int free_loopback_port();  // 0 when none could be reserved
bool port_open(int port);

// One directory level, without following links: links and other special
// entries are reported as neither a directory nor a file.
struct DirEntry {
  std::string name;
  bool is_dir = false, is_file = false;
  int64_t mtime_ms = 0, size = 0;
};
std::vector<DirEntry> read_dir(const std::string &dir);

// A directory only the current user can open (POSIX: mode 0700 and owned
// by the user; Windows: a protected DACL that grants only the user).
bool private_dir(const std::string &path, std::string &error);

// --detach. The parent starts a background copy of this command and waits
// up to timeout_ms for its first line; the copy writes that line to
// `ready`. POSIX forks; Windows starts this executable again with `args`
// and hands it the pipe, and the second run finds it here. Output of the
// background process goes to `log_path`.
struct Detached {
  bool parent = false;
  std::string line;   // parent: what the background process reported
  int ready = -1;     // background process: where to report
  std::string error;  // could not start
};
Detached detach(const std::vector<std::string> &args, const std::string &log_path, int timeout_ms);

}  // namespace tureen::cli::dio
