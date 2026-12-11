// Command catalog of the tureen CLI: groups, summaries and examples for
// `tureen --help`, `tureen help --json`, per-command examples and
// "did you mean" suggestions (specs/product/DEVELOPER_EXPERIENCE.md#cli).
#pragma once

#include <cstdio>
#include <string>
#include <vector>

#include "json.h"

namespace tureen::cli::help {

struct Command {
  const char *name;
  const char *group;
  const char *summary;
  const char *examples;  // newline-separated command lines, may be empty
};

const std::vector<Command> &commands();
// Commands and aliases accepted as the first argument.
std::vector<std::string> names();
const Command *find(const std::string &name);  // resolves aliases
void print_usage(std::FILE *f);
// "Examples:" and the guide link after `tureen <cmd> --help`.
void print_examples(const std::string &name);
// Commands, aliases, global flags and exit codes for agents.
json::Value catalog();

}  // namespace tureen::cli::help
