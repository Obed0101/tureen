#include "ui.h"

#include <algorithm>
#include <array>
#include <cstdlib>
#include <cstring>

#include "common.h"

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <io.h>
#include <windows.h>
#ifndef ENABLE_VIRTUAL_TERMINAL_PROCESSING
#define ENABLE_VIRTUAL_TERMINAL_PROCESSING 0x0004
#endif
#else
#include <sys/ioctl.h>
#include <unistd.h>
#endif

namespace tureen::cli::ui {

namespace {

ColorMode g_color = ColorMode::Auto;
bool g_machine = false;

bool dumb_term() {
  const char *t = std::getenv("TERM");
  return t && std::strcmp(t, "dumb") == 0;
}

#if defined(_WIN32)
// Windows 10 and later interpret ANSI sequences once the console has
// virtual terminal processing; older consoles get plain text.
bool vt(std::FILE *f) {
  HANDLE h = GetStdHandle(f == stderr ? STD_ERROR_HANDLE : STD_OUTPUT_HANDLE);
  DWORD mode = 0;
  if (h == INVALID_HANDLE_VALUE || !GetConsoleMode(h, &mode)) return false;
  if (mode & ENABLE_VIRTUAL_TERMINAL_PROCESSING) return true;
  return SetConsoleMode(h, mode | ENABLE_VIRTUAL_TERMINAL_PROCESSING) != 0;
}
#endif

}  // namespace

void configure(ColorMode color, bool machine) {
  g_color = color;
  g_machine = machine;
}

bool machine() { return g_machine; }

bool parse_color(const std::string &s, ColorMode &out) {
  if (s == "auto") out = ColorMode::Auto;
  else if (s == "always") out = ColorMode::Always;
  else if (s == "never") out = ColorMode::Never;
  else return false;
  return true;
}

bool tty(std::FILE *f) {
#if defined(_WIN32)
  return _isatty(_fileno(f)) != 0;
#else
  return ::isatty(::fileno(f)) != 0;
#endif
}

bool color(std::FILE *f) {
  if (g_machine || g_color == ColorMode::Never) return false;
  if (g_color == ColorMode::Always) return true;
  const char *nc = std::getenv("NO_COLOR");
  if ((nc && *nc) || dumb_term() || !tty(f)) return false;
#if defined(_WIN32)
  return vt(f);
#else
  return true;
#endif
}

bool dynamic(std::FILE *f) {
  if (g_machine || dumb_term() || !tty(f)) return false;
#if defined(_WIN32)
  return vt(f);
#else
  return true;
#endif
}

size_t width(std::FILE *f) {
#if defined(_WIN32)
  CONSOLE_SCREEN_BUFFER_INFO info;
  HANDLE h = GetStdHandle(f == stderr ? STD_ERROR_HANDLE : STD_OUTPUT_HANDLE);
  if (tty(f) && GetConsoleScreenBufferInfo(h, &info)) {
    int w = info.srWindow.Right - info.srWindow.Left + 1;
    if (w >= 20) return static_cast<size_t>(w);
  }
#else
  winsize ws{};
  if (tty(f) && ::ioctl(::fileno(f), TIOCGWINSZ, &ws) == 0 && ws.ws_col >= 20) return ws.ws_col;
#endif
  if (const char *c = std::getenv("COLUMNS")) {
    long n = std::strtol(c, nullptr, 10);
    if (n >= 20 && n <= 1000) return static_cast<size_t>(n);
  }
  return 80;
}

std::string paint(std::FILE *f, Style s, const std::string &text) {
  if (s == Style::None || text.empty() || !color(f)) return text;
  const char *code = "0";
  switch (s) {
    case Style::Bold: code = "1"; break;
    case Style::Dim: code = "2"; break;
    case Style::Red: code = "1;31"; break;
    case Style::Green: code = "32"; break;
    case Style::Yellow: code = "33"; break;
    case Style::Cyan: code = "36"; break;
    case Style::None: break;
  }
  return std::string("\x1b[") + code + "m" + text + "\x1b[0m";
}

std::string status_word(std::FILE *f, const std::string &status, size_t pad) {
  std::string word = status == "error" ? "ERROR" : status;
  Style s = status == "ok" ? Style::Green : status == "warn" ? Style::Yellow : Style::Red;
  std::string padding(word.size() < pad ? pad - word.size() : 0, ' ');
  return paint(f, s, word) + padding;
}

namespace {

// Splits `text` into lines of at most `w` columns at spaces.
std::vector<std::string> wrap(const std::string &text, size_t w) {
  std::vector<std::string> out;
  if (w == 0 || text.size() <= w) return {text};
  std::string line;
  size_t i = 0;
  while (i < text.size()) {
    size_t sp = text.find(' ', i);
    std::string word = text.substr(i, sp == std::string::npos ? std::string::npos : sp - i);
    i = sp == std::string::npos ? text.size() : sp + 1;
    while (word.size() > w) {  // a long path or URL: hard break
      if (!line.empty()) {
        out.push_back(line);
        line.clear();
      }
      out.push_back(word.substr(0, w));
      word = word.substr(w);
    }
    if (!line.empty() && line.size() + 1 + word.size() > w) {
      out.push_back(line);
      line.clear();
    }
    line += (line.empty() ? "" : " ") + word;
  }
  if (!line.empty() || out.empty()) out.push_back(line);
  return out;
}

}  // namespace

std::string table(std::FILE *f, const std::vector<std::string> &head, const std::vector<std::vector<Cell>> &rows,
                  size_t max_width) {
  size_t n = head.size();
  std::vector<size_t> w(n, 0);
  for (size_t c = 0; c < n; c++) w[c] = head[c].size();
  for (const auto &r : rows)
    for (size_t c = 0; c < n && c < r.size(); c++) w[c] = std::max(w[c], r[c].text.size());
  // "| a | b | c |": 3 columns per separator plus the outer bars.
  size_t fixed = 1;
  for (size_t c = 0; c + 1 < n; c++) fixed += w[c] + 3;
  size_t last = n ? w[n - 1] : 0;
  if (max_width && n && fixed + last + 3 > max_width)
    last = std::max<size_t>(20, max_width > fixed + 3 ? max_width - fixed - 3 : 20);
  if (n) w[n - 1] = std::min(w[n - 1], last);
  std::string rule = "+";
  for (size_t c = 0; c < n; c++) rule += std::string(w[c] + 2, '-') + "+";
  rule += "\n";
  auto line = [&](const std::vector<Cell> &cells, bool header) {
    std::vector<std::vector<std::string>> parts(n);
    size_t height = 1;
    for (size_t c = 0; c < n; c++) {
      std::string t = c < cells.size() ? cells[c].text : "";
      parts[c] = c + 1 == n ? wrap(t, w[c]) : std::vector<std::string>{t};
      height = std::max(height, parts[c].size());
    }
    std::string out;
    for (size_t k = 0; k < height; k++) {
      out += "|";
      for (size_t c = 0; c < n; c++) {
        std::string t = k < parts[c].size() ? parts[c][k] : "";
        std::string pad(w[c] > t.size() ? w[c] - t.size() : 0, ' ');
        Style s = header ? Style::Bold : c < cells.size() ? cells[c].style : Style::None;
        out += " " + paint(f, s, t) + pad + " |";
      }
      out += "\n";
    }
    return out;
  };
  std::vector<Cell> hc;
  for (const auto &h : head) hc.push_back({h, Style::Bold});
  std::string out = rule + line(hc, true) + rule;
  for (const auto &r : rows) out += line(r, false);
  return out + rule;
}

size_t edit_distance(const std::string &a, const std::string &b) {
  size_t n = a.size(), m = b.size();
  std::vector<std::vector<size_t>> d(n + 1, std::vector<size_t>(m + 1, 0));
  for (size_t i = 0; i <= n; i++) d[i][0] = i;
  for (size_t j = 0; j <= m; j++) d[0][j] = j;
  for (size_t i = 1; i <= n; i++)
    for (size_t j = 1; j <= m; j++) {
      size_t cost = a[i - 1] == b[j - 1] ? 0 : 1;
      d[i][j] = std::min({d[i - 1][j] + 1, d[i][j - 1] + 1, d[i - 1][j - 1] + cost});
      if (i > 1 && j > 1 && a[i - 1] == b[j - 2] && a[i - 2] == b[j - 1])
        d[i][j] = std::min(d[i][j], d[i - 2][j - 2] + 1);
    }
  return d[n][m];
}

std::string suggest(const std::string &input, const std::vector<std::string> &candidates) {
  if (input.empty() || input.size() > 64) return "";
  std::string best;
  size_t best_d = 0;
  // Compare without leading dashes so "-json" finds "--json".
  auto bare = [](const std::string &s) { return s.substr(std::min(s.find_first_not_of('-'), s.size())); };
  std::string in = bare(input);
  size_t limit = std::max<size_t>(1, std::min<size_t>(3, in.size() / 3));
  for (const auto &c : candidates) {
    size_t d = edit_distance(in, bare(c));
    if (d <= limit && (best.empty() || d < best_d)) {
      best = c;
      best_d = d;
    }
  }
  if (!best.empty()) return best;
  if (in.size() >= 3)
    for (const auto &c : candidates)
      if (bare(c).compare(0, in.size(), in) == 0) return c;
  return "";
}

std::string default_fix(const std::string &code) {
  struct Fix {
    const char *code, *fix;
  };
  static constexpr std::array<Fix, 8> fixes{{
      {"E_STALE_REF", "run `tureen snapshot` and use the new refs"},
      {"E_NAVIGATED", "the page navigated during the request; run `tureen snapshot` and retry"},
      {"E_PERMISSION_DENIED", "see why with `tureen permissions explain <operation>`"},
      {"E_RUNTIME_GONE", "the dev runtime exited; check `tureen logs --level error` and restart `tureen dev`"},
      {"E_SESSION_UNAVAILABLE", "run `tureen session list`, or start a session with `tureen dev --detach`"},
      {"E_DEVICE_LOCKED", "another client holds the session lock; retry when it finishes"},
      {"E_TIMEOUT", "retry; check `tureen logs --level error` for a stuck page"},
      {"E_EVAL", "check the expression; page errors are in `tureen logs --level error`"},
  }};
  for (const auto &f : fixes)
    if (code == f.code) return f.fix;
  return "";
}

std::string docs_url(const std::string &code) {
  std::string anchor;
  for (char c : code) anchor += static_cast<char>(c >= 'A' && c <= 'Z' ? c - 'A' + 'a' : c);
  return "https://github.com/Obed0101/tureen/blob/main/docs/guides/errors.md#" + anchor;
}

const char *guide_url() { return "https://github.com/Obed0101/tureen/blob/main/docs/guides/cli.md"; }

void step(int n, int total, const std::string &text) {
  if (g_machine) return;
  std::string prefix = "[" + std::to_string(n) + "/" + std::to_string(total) + "]";
  std::fprintf(stderr, "%s %s\n", paint(stderr, Style::Cyan, prefix).c_str(), text.c_str());
  std::fflush(stderr);
}

std::string bytes(uint64_t n) {
  constexpr std::array<const char *, 5> unit = {"B", "KiB", "MiB", "GiB", "TiB"};
  double v = static_cast<double>(n);
  size_t u = 0;
  while (v >= 1024 && u + 1 < unit.size()) {
    v /= 1024;
    u++;
  }
  std::array<char, 32> buf{};
  if (u == 0) std::snprintf(buf.data(), buf.size(), "%llu B", static_cast<unsigned long long>(n));
  else std::snprintf(buf.data(), buf.size(), "%.1f %s", v, unit.at(u));
  return buf.data();
}

Progress::Progress(std::string label) : label_(std::move(label)), on_(!g_machine && tty(stderr)) {}

Progress::~Progress() {
  if (drawn_) std::fputc('\n', stderr);
}

void Progress::draw(const std::string &detail) {
  // Carriage return and spaces work on any terminal, including TERM=dumb.
  std::string text = label_ + (detail.empty() ? "" : "  " + detail);
  size_t w = width(stderr);
  if (text.size() >= w) text.resize(w - 1);
  std::string pad(last_len_ > text.size() ? last_len_ - text.size() : 0, ' ');
  std::fprintf(stderr, "\r%s%s", text.c_str(), pad.c_str());
  std::fflush(stderr);
  last_len_ = text.size();
  drawn_ = true;
}

void Progress::update(const std::string &detail) {
  if (!on_) return;
  int64_t now = now_ms();
  if (drawn_ && now - last_ms_ < 100) return;
  last_ms_ = now;
  draw(detail);
}

void Progress::finish(const std::string &detail) {
  if (!on_) return;
  draw(detail);
  std::fputc('\n', stderr);
  std::fflush(stderr);
  drawn_ = false;
  on_ = false;
}

// ---------------------------------------------------------------- tureen dev

bool DevStatus::enable() {
  on_ = dynamic(stderr) && tty(stdout);
  return on_;
}

std::vector<std::string> DevStatus::lines() const {
  auto row = [](const char *k, const std::string &v) {
    std::string key = k;
    key.resize(10, ' ');
    return " " + key + v;
  };
  int64_t up = started_ms ? std::max<int64_t>(0, (now_ms() - started_ms) / 1000) : 0;
  std::array<char, 32> clock{};
  std::snprintf(clock.data(), clock.size(), "%lld:%02lld:%02lld", static_cast<long long>(up / 3600),
                static_cast<long long>(up / 60 % 60), static_cast<long long>(up % 60));
  std::string wins;
  for (const auto &w : windows) wins += (wins.empty() ? "" : ", ") + w;
  std::vector<std::string> out;
  std::string title = "-- tureen dev " + (session.empty() ? std::string() : session + " ");
  out.push_back(title + std::string(title.size() < 60 ? 60 - title.size() : 0, '-'));
  out.push_back(row("app", app));
  out.push_back(row("state", state + "   uptime " + clock.data()));
  out.push_back(row("runtime", (runtime.empty() ? "connecting" : runtime) + "   mode " + mode));
  out.push_back(row("url", url.empty() ? "-" : url));
  out.push_back(row("windows", wins.empty() ? "none ready yet" : wins));
  out.push_back(row("reloads", std::to_string(reloads) + " ok, " + std::to_string(failed) + " failed" +
                                   (last_update.empty() ? "" : "   last: " + last_update)));
  out.push_back(row("console", std::to_string(errors) + " errors, " + std::to_string(warnings) + " warnings" +
                                   (errors ? "   (tureen logs --level error)" : "")));
  out.push_back(row("devices", "local   clients " + std::to_string(clients)));
  out.push_back(" Ctrl+C stops the session; --no-status prints plain logs");
  return out;
}

void DevStatus::erase() {
  if (!shown_) return;
  // Up to the first line of the block, then clear to the end of the screen.
  std::fprintf(stderr, "\x1b[%luA\r\x1b[J", static_cast<unsigned long>(shown_));
  shown_ = 0;
}

void DevStatus::draw() {
  size_t w = width(stderr);
  std::string out;
  for (auto l : last_) {
    if (l.size() >= w) l.resize(w - 1);  // a wrapped line would break the line count
    if (l.rfind("--", 0) == 0) l = paint(stderr, Style::Bold, l);
    out += l + "\n";
  }
  std::fputs(out.c_str(), stderr);
  std::fflush(stderr);
  shown_ = last_.size();
  drawn_ms_ = now_ms();
}

void DevStatus::print(const std::string &line) {
  if (!on_) {
    std::fprintf(stderr, "%s\n", line.c_str());
    return;
  }
  erase();
  std::fprintf(stderr, "%s\n", line.c_str());
  last_ = lines();
  draw();
}

void DevStatus::tick() {
  if (!on_) return;
  auto next = lines();
  if (shown_ && next == last_) return;
  // The uptime changes every second; anything else redraws at once.
  if (shown_ && next.size() == last_.size() && now_ms() - drawn_ms_ < 1000) {
    bool only_clock = true;
    for (size_t i = 0; i < next.size(); i++)
      if (i != 2 && next[i] != last_[i]) only_clock = false;
    if (only_clock) return;
  }
  erase();
  last_ = std::move(next);
  draw();
}

void DevStatus::close() {
  if (!on_) return;
  erase();
  on_ = false;
}

}  // namespace tureen::cli::ui
