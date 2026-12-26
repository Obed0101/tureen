// Portable parts of the Windows PAL that follow the C++ safety profile
// (specs/security/CPP_SAFETY_PROFILE.md, stage 2): window handles in
// GWLP_USERDATA, owned PostMessageW payloads, HTTP jobs by handle and the
// CF_HTML offsets. No Windows headers, so tests/test_safety.cpp runs them on
// every platform.
#pragma once
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include "../../safety/checked.h"
#include "../../safety/handle.h"
#include "../../safety/sync.h"

namespace tureen::pal_win {

// Release the creator's COM reference when the registration call returns.
template <class I, class T>
auto initial_ref(std::unique_ptr<T> object) {
  auto release = [](I *p) { p->Release(); };
  return std::unique_ptr<I, decltype(release)>(object.release(), release);
}

// ---- window handles in GWLP_USERDATA ----

// The window slot holds the 64-bit value of a Handle, never a pointer. A
// value read from a window of another class, or from a destroyed window,
// resolves to nothing or to a window whose hwnd differs; callers check both.
template <class T>
std::int64_t to_userdata(safety::Handle<T> h) noexcept {
  return static_cast<std::int64_t>(h.value());
}
template <class T>
safety::Handle<T> from_userdata(std::int64_t v) noexcept {
  return safety::Handle<T>::from_value(static_cast<std::uint64_t>(v));
}

// ---- calls posted to the main thread ----

// The message carries only an id; the call stays here. A message that is
// never delivered leaks nothing (close() destroys what is left), and a post
// that failed is taken back, so the call cannot run after its caller freed
// what it uses. Thread safe.
class PostQueue {
 public:
  using Call = std::function<void()>;

  // Stores the call and returns its id (never 0), or 0 when closed.
  std::uint64_t push(Call call) {
    if (!call) return 0;
    return state_.with([&call](State &s) -> std::uint64_t {
      if (s.closed) return 0;
      std::uint64_t id = s.next++;
      s.calls.emplace(id, std::move(call));
      return id;
    });
  }

  // Removes and returns the call; empty if the id is unknown, already
  // taken or closed. Run it outside any lock.
  Call take(std::uint64_t id) {
    return state_.with([id](State &s) -> Call {
      auto it = s.calls.find(id);
      if (it == s.calls.end()) return {};
      Call c = std::move(it->second);
      s.calls.erase(it);
      return c;
    });
  }

  // Refuses new calls and destroys the waiting ones without running them.
  void close() {
    std::map<std::uint64_t, Call> left = state_.with([](State &s) {
      s.closed = true;
      std::map<std::uint64_t, Call> out;
      out.swap(s.calls);
      return out;
    });
    left.clear();  // outside the lock: a destructor may post again
  }

  std::size_t size() const {
    return state_.with([](const State &s) { return s.calls.size(); });
  }

 private:
  struct State {
    std::map<std::uint64_t, Call> calls;
    std::uint64_t next = 1;
    bool closed = false;
  };
  safety::Guarded<State> state_;
};

// ---- jobs with a worker thread ----

// Jobs referred to by handle. The main thread owns the job record; a worker
// gets only its own shared state and the handle value, and posts its result
// back by handle. Workers are joined, never detached: reap() once the result
// arrived, shutdown() for the rest. A handle stays valid until its record is
// taken and its worker reaped; after that it is stale. Thread safe; callbacks
// run outside the lock.
template <class Job>
class JobRegistry {
 public:
  using Id = safety::Handle<Job>;

  JobRegistry() = default;
  JobRegistry(const JobRegistry &) = delete;
  JobRegistry &operator=(const JobRegistry &) = delete;
  ~JobRegistry() { shutdown([](Job &) {}); }

  // Registers a job. Invalid handle after shutdown or for a null job.
  Id add(std::unique_ptr<Job> job) {
    if (!job) return {};
    return state_.with([&job](State &s) -> Id {
      if (s.closed) return {};
      auto slot = std::make_unique<Slot>();
      slot->job = std::move(job);
      safety::Handle<Slot> h = s.table.insert(std::move(slot));
      if (!h.valid()) return {};
      s.live.insert(h.value());
      return to_id(h);
    });
  }

  // Calls f(job) under the lock. False if the record is gone.
  template <class F>
  bool with(Id id, F &&f) {
    return state_.with([id, &f](State &s) {
      Slot *slot = s.table.resolve(to_slot(id));
      if (!slot || !slot->job) return false;
      f(*slot->job);
      return true;
    });
  }

  // Hands the worker of `id` to the registry. If the handle is stale (the
  // job ended meanwhile) the worker is joined here and false is returned.
  bool attach(Id id, std::thread worker) {
    std::thread orphan = state_.with([id, &worker](State &s) -> std::thread {
      Slot *slot = s.table.resolve(to_slot(id));
      if (!slot || s.closed || slot->worker.joinable()) return std::move(worker);
      slot->worker = std::move(worker);
      return std::thread();
    });
    if (!orphan.joinable()) return true;
    orphan.join();
    return false;
  }

  // Removes and returns the record; null if it is already gone. The slot
  // stays until its worker is reaped.
  std::unique_ptr<Job> take(Id id) {
    return state_.with([id](State &s) -> std::unique_ptr<Job> {
      safety::Handle<Slot> h = to_slot(id);
      Slot *slot = s.table.resolve(h);
      if (!slot || !slot->job) return nullptr;
      std::unique_ptr<Job> job = std::move(slot->job);
      if (!slot->worker.joinable()) forget(s, h);
      return job;
    });
  }

  // Joins the worker of `id` (it has posted its result, so it is ending)
  // and frees the slot if the record is gone too.
  void reap(Id id) {
    std::thread worker = state_.with([id](State &s) -> std::thread {
      safety::Handle<Slot> h = to_slot(id);
      Slot *slot = s.table.resolve(h);
      if (!slot) return std::thread();
      std::thread t = std::move(slot->worker);
      if (!slot->job) forget(s, h);
      return t;
    });
    if (worker.joinable()) worker.join();
  }

  // Refuses new jobs, calls stop(job) on every record still present (for
  // example to close the handle a worker blocks on), joins every worker and
  // destroys the records. Every handle is stale afterwards.
  template <class Stop>
  void shutdown(Stop &&stop) {
    struct Left {
      std::vector<std::unique_ptr<Job>> jobs;
      std::vector<std::thread> workers;
    };
    Left left = state_.with([](State &s) {
      s.closed = true;
      Left out;
      for (std::uint64_t v : std::set<std::uint64_t>(s.live)) {
        safety::Handle<Slot> h = safety::Handle<Slot>::from_value(v);
        Slot *slot = s.table.resolve(h);
        if (!slot) continue;
        if (slot->job) out.jobs.push_back(std::move(slot->job));
        if (slot->worker.joinable()) out.workers.push_back(std::move(slot->worker));
        forget(s, h);
      }
      return out;
    });
    for (auto &job : left.jobs) stop(*job);
    for (auto &t : left.workers) t.join();
  }

  // Slots in use (records or workers not yet reaped).
  std::size_t size() const {
    return state_.with([](const State &s) { return s.table.size(); });
  }

 private:
  struct Slot {
    std::unique_ptr<Job> job;
    std::thread worker;  // joined or moved out before the slot is destroyed
  };
  struct State {
    safety::HandleTable<Slot> table;
    std::set<std::uint64_t> live;
    bool closed = false;
  };

  static Id to_id(safety::Handle<Slot> h) noexcept { return Id{h.index, h.generation}; }
  static safety::Handle<Slot> to_slot(Id id) noexcept { return safety::Handle<Slot>{id.index, id.generation}; }
  static void forget(State &s, safety::Handle<Slot> h) {
    s.live.erase(h.value());
    s.table.destroy(h);
  }

  safety::Guarded<State> state_;
};

// ---- CF_HTML ----
// https://learn.microsoft.com/windows/win32/dataxchg/html-clipboard-format

// The ten-digit decimal form used in the CF_HTML header.
inline bool append_offset(std::string &out, std::size_t v) {
  std::string digits = std::to_string(v);
  if (digits.size() > 10) return false;
  out.append(10 - digits.size(), '0');
  out += digits;
  return true;
}

// A CF_HTML document around `fragment`, or nullopt if an offset does not fit.
inline std::optional<std::string> cf_html(const std::string &fragment) {
  const std::string pre = "<html><body>\r\n<!--StartFragment-->";
  const std::string post = "<!--EndFragment-->\r\n</body>\r\n</html>";
  auto header = [](std::size_t start_html, std::size_t end_html, std::size_t start_frag,
                   std::size_t end_frag) -> std::optional<std::string> {
    std::string h = "Version:0.9\r\nStartHTML:";
    if (!append_offset(h, start_html)) return std::nullopt;
    h += "\r\nEndHTML:";
    if (!append_offset(h, end_html)) return std::nullopt;
    h += "\r\nStartFragment:";
    if (!append_offset(h, start_frag)) return std::nullopt;
    h += "\r\nEndFragment:";
    if (!append_offset(h, end_frag)) return std::nullopt;
    h += "\r\n";
    return h;
  };
  std::optional<std::string> probe = header(0, 0, 0, 0);
  if (!probe) return std::nullopt;
  std::size_t start_html = probe->size();
  std::optional<std::size_t> start_frag = safety::checked_add(start_html, pre.size());
  if (!start_frag) return std::nullopt;
  std::optional<std::size_t> end_frag = safety::checked_add(*start_frag, fragment.size());
  if (!end_frag) return std::nullopt;
  std::optional<std::size_t> end_html = safety::checked_add(*end_frag, post.size());
  if (!end_html) return std::nullopt;
  std::optional<std::string> out = header(start_html, *end_html, *start_frag, *end_frag);
  if (!out) return std::nullopt;
  *out += pre;
  *out += fragment;
  *out += post;
  return out;
}

// The number after `key` in the CF_HTML header (the first 1 KiB), or nullopt
// if it is missing, negative or does not fit in size_t. Clipboard data comes
// from other processes, so every step is checked.
inline std::optional<std::size_t> cf_html_offset(std::string_view cf, std::string_view key) {
  std::size_t at = cf.find(key);
  if (at == std::string_view::npos || at > 1024) return std::nullopt;
  std::size_t pos = at + key.size();  // at + key.size() <= cf.size() since find matched
  while (pos < cf.size() && (cf[pos] == ' ' || cf[pos] == '\t')) pos++;
  std::size_t start = pos;
  std::size_t value = 0;
  while (pos < cf.size() && cf[pos] >= '0' && cf[pos] <= '9') {
    std::optional<std::size_t> times_ten = safety::checked_mul<std::size_t>(value, 10);
    if (!times_ten) return std::nullopt;
    std::optional<std::size_t> next = safety::checked_add<std::size_t>(*times_ten, static_cast<std::size_t>(cf[pos] - '0'));
    if (!next) return std::nullopt;
    value = *next;
    pos++;
  }
  if (pos == start) return std::nullopt;
  return value;
}

// The fragment of a CF_HTML document (or the whole HTML part if the fragment
// offsets are unusable); empty if neither range lies inside `cf`.
inline std::string html_fragment(std::string_view cf) {
  auto range = [cf](std::string_view start_key, std::string_view end_key) -> std::optional<std::string> {
    std::optional<std::size_t> s = cf_html_offset(cf, start_key), e = cf_html_offset(cf, end_key);
    if (!s || !e || *e < *s) return std::nullopt;
    std::optional<safety::Span<const char>> part = safety::try_subspan(safety::Span<const char>(cf), *s, *e - *s);
    if (!part) return std::nullopt;
    return std::string(part->begin(), part->end());
  };
  if (std::optional<std::string> f = range("StartFragment:", "EndFragment:")) return *f;
  if (std::optional<std::string> f = range("StartHTML:", "EndHTML:")) return *f;
  return {};
}

}  // namespace tureen::pal_win
