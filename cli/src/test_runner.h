// Local WebView tests. Sessions belong to a single test case.
#pragma once
#include "session.h"

namespace tureen::cli::testing {
using json::Value;
using Maybe = std::optional<Value>;

int main(const std::string &command, const std::vector<std::string> &args);
Maybe eval(const SessionInfo &session, const std::string &js, Error &error);
std::string str(const Value &object, const char *key);
// Private, project-relative storage. Refuse symlinks and shared writable directories.
std::string private_dir(const std::string &project, const char *category);
std::optional<std::string> bounded_file(const std::string &path, size_t limit);
bool valid_id(const std::string &name, const std::string &prefix);
Maybe collect(const SessionInfo &session, const std::string &test, const std::string &reason,
              int64_t duration, Error &error);
Maybe evidence_get(const std::string &project, const std::string &id, Error &error);
std::string digest(const std::string &data);
std::string redact(std::string text);
bool valid_tape(const Value &tape);
// Turn validated recorded actions into a live, editable test module.
std::string export_test(const Value &tape);
}  // namespace tureen::cli::testing
