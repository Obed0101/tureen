// Dev sessions: the registry of running `tureen dev` hosts and the client
// side of their control socket (specs/product/DEVELOPER_EXPERIENCE.md#daemon).
//
// Each `tureen dev` process is the daemon of one session. It listens on a
// Unix socket in a directory only the user can open (Windows: a named pipe
// whose DACL grants only the user, see devio.h) and writes a small
// description file in that directory. Commands such as `tureen snapshot`
// find the session for the current project and send one JSON request per
// line.
#pragma once

#include <optional>
#include <string>
#include <vector>

#include "common.h"
#include "json.h"

namespace tureen::cli {

struct SessionInfo {
  std::string id, project, socket, url, mode;
  int64_t pid = 0;
  int64_t started_ms = 0;
};

// $XDG_RUNTIME_DIR/tureen or $TMPDIR/tureen-<uid>, created with mode 0700.
// Fails if it exists with another owner, other permissions or as a link.
// Windows: %LOCALAPPDATA%\tureen\sessions with a protected user-only DACL.
std::optional<std::string> session_dir(Error &err);
std::vector<SessionInfo> list_sessions();  // live sessions; stale files are removed
// --session, or the single live session of the project in `a`.
std::optional<SessionInfo> pick_session(const Args &a, Error &err);
std::optional<SessionInfo> find_session(const std::string &id, Error &err);
std::optional<json::Value> install_local(const std::string &project, Error &err);
std::string random_hex(size_t bytes);
// A long-lived client propagates one lease identity to its CLI children.
void start_lock_client(const std::string &kind);

// Sends {"id":1,"op":op,"args":args} and waits for the reply. On success
// returns the reply's "value"; on failure fills `err`.
std::optional<json::Value> session_call(const SessionInfo &s, const std::string &op, const json::Value &args,
                                        Error &err, int timeout_ms = 30000);

json::Value session_json(const SessionInfo &s);

}  // namespace tureen::cli
