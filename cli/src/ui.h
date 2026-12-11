// Human output layer of the tureen CLI: colors, tables, suggestions,
// progress lines and the live status view of `tureen dev`
// (specs/product/DEVELOPER_EXPERIENCE.md#human-output). ASCII and ANSI
// only. Machine output (--json) never goes through here and never has
// escape sequences.
#pragma once

#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

namespace tureen::cli::ui {

enum class ColorMode { Auto, Always, Never };

// Set once by main from the global flags.
void configure(ColorMode color, bool machine);
bool machine();  // --json was given
// Parses auto|always|never.
bool parse_color(const std::string &s, ColorMode &out);

// True when `f` is a terminal.
bool tty(std::FILE *f);
// ANSI colors on `f`: --color always, or auto with a terminal, TERM other
// than "dumb" and NO_COLOR unset or empty. Never in machine mode.
bool color(std::FILE *f);
// Cursor movement on `f` (progress lines, the dev status view): a terminal,
// TERM other than "dumb", not machine mode. NO_COLOR does not disable it.
bool dynamic(std::FILE *f);
// Terminal columns of `f`, else $COLUMNS, else 80.
size_t width(std::FILE *f);

enum class Style { None, Bold, Dim, Red, Green, Yellow, Cyan };
std::string paint(std::FILE *f, Style s, const std::string &text);
// ok, warn, error: the doctor status word, padded to `pad` columns.
std::string status_word(std::FILE *f, const std::string &status, size_t pad = 0);

// ASCII table with a header row. Columns are padded to their widest cell;
// the last column wraps at `max_width` when it is not 0. Styles apply after
// padding, so escape sequences never break the alignment.
struct Cell {
  std::string text;
  Style style = Style::None;
};
std::string table(std::FILE *f, const std::vector<std::string> &head, const std::vector<std::vector<Cell>> &rows,
                  size_t max_width);

// Restricted edit distance (insertions, deletions, substitutions and
// adjacent transpositions).
size_t edit_distance(const std::string &a, const std::string &b);
// The closest candidate within a small distance, or a candidate that starts
// with `input` (at least 3 characters); "" when none. Ties keep list order.
std::string suggest(const std::string &input, const std::vector<std::string> &candidates);

// A fix for errors that arrive without one (most come from a dev session
// or the runtime); "" when there is no generic advice.
std::string default_fix(const std::string &code);
// Documentation for an error code: the error index anchor.
std::string docs_url(const std::string &code);
// The CLI guide.
const char *guide_url();

// "[n/total] text" on stderr; nothing in machine mode.
void step(int n, int total, const std::string &text);

// One progress line on stderr, rewritten in place on a terminal. Prints
// nothing when stderr is not a terminal or in machine mode.
class Progress {
 public:
  explicit Progress(std::string label);
  ~Progress();
  Progress(const Progress &) = delete;
  Progress &operator=(const Progress &) = delete;
  void update(const std::string &detail);  // at most every 100 ms
  void finish(const std::string &detail);
 private:
  void draw(const std::string &detail);
  std::string label_;
  bool on_ = false, drawn_ = false;
  size_t last_len_ = 0;
  int64_t last_ms_ = 0;
};

// Byte counts as "12.3 MiB".
std::string bytes(uint64_t n);

// Live status block of `tureen dev`, kept at the bottom of the terminal
// while log lines scroll above it. Disabled unless enable() is called with
// a terminal on stdout and stderr.
class DevStatus {
 public:
  // fields shown
  std::string app, session, mode, url, runtime, last_update, state = "starting";
  int64_t started_ms = 0, reloads = 0, failed = 0, errors = 0, warnings = 0, clients = 0;
  std::vector<std::string> windows;

  bool enable();  // returns whether the view is on
  bool on() const { return on_; }
  void print(const std::string &line);  // a log line above the block
  void tick();                          // redraw when changed or once a second
  void close();                         // erase the block
  std::vector<std::string> lines() const;
 private:
  void erase();
  void draw();
  bool on_ = false;
  size_t shown_ = 0;
  std::vector<std::string> last_;
  int64_t drawn_ms_ = 0;
};

}  // namespace tureen::cli::ui
