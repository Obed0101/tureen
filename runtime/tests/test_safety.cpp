// Unit tests for the header-only safety helpers in src/safety
// (specs/security/CPP_SAFETY_PROFILE.md, Layer 2). Trapping paths are not
// run here; the try_ variants and alive() report the same conditions.
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

// Test the checked build of Borrow whatever the build type.
#define TUREEN_BORROW_CHECKS 1

#include "check.h"
#include "pal/linux/async_ops.h"
#include "pal/linux/window_registry.h"
#include "safety/checked.h"
#include "safety/handle.h"
#include "safety/owned.h"
#include "safety/sync.h"
#include "safety/unsafe.h"

using namespace tureen::safety;

TEST(checked_add) {
  CHECK(checked_add<std::uint8_t>(200, 55) == std::optional<std::uint8_t>(255));
  CHECK(!checked_add<std::uint8_t>(200, 56));
  CHECK(checked_add<std::uint64_t>(UINT64_MAX - 1, 1) == std::optional<std::uint64_t>(UINT64_MAX));
  CHECK(!checked_add<std::uint64_t>(UINT64_MAX, 1));
  CHECK(checked_add<int>(INT32_MAX - 1, 1) == std::optional<int>(INT32_MAX));
  CHECK(!checked_add<int>(INT32_MAX, 1));
  CHECK(!checked_add<int>(INT32_MIN, -1));
  CHECK(checked_add<int>(INT32_MIN, 1) == std::optional<int>(INT32_MIN + 1));
  CHECK(checked_add<int>(INT32_MAX, INT32_MIN) == std::optional<int>(-1));
  CHECK(checked_add<std::int64_t>(INT64_MAX, 0) == std::optional<std::int64_t>(INT64_MAX));
}

TEST(checked_mul) {
  CHECK(checked_mul<std::size_t>(0, SIZE_MAX) == std::optional<std::size_t>(0));
  CHECK(checked_mul<std::size_t>(SIZE_MAX, 1) == std::optional<std::size_t>(SIZE_MAX));
  CHECK(!checked_mul<std::size_t>(SIZE_MAX, 2));
  CHECK(checked_mul<unsigned>(65535u, 65537u) == std::optional<unsigned>(4294967295u));
  CHECK(!checked_mul<unsigned>(65536u, 65536u));
  CHECK(checked_mul<int>(46340, 46340) == std::optional<int>(2147395600));
  CHECK(!checked_mul<int>(46341, 46341));
  CHECK(checked_mul<int>(-46340, 46340) == std::optional<int>(-2147395600));
  CHECK(!checked_mul<int>(-46341, 46341));
  CHECK(!checked_mul<int>(46341, -46341));
  CHECK(checked_mul<int>(-46340, -46340) == std::optional<int>(2147395600));
  CHECK(!checked_mul<int>(-46341, -46341));
  CHECK(!checked_mul<int>(INT32_MIN, -1));
  CHECK(!checked_mul<int>(-1, INT32_MIN));
  CHECK(checked_mul<int>(INT32_MIN, 1) == std::optional<int>(INT32_MIN));
  CHECK(checked_mul<int>(0, INT32_MIN) == std::optional<int>(0));
  CHECK(!checked_mul<std::int64_t>(INT64_MAX, 2));
}

TEST(span_basics) {
  std::vector<int> v{1, 2, 3, 4};
  Span<int> s(v);
  CHECK_EQ(s.size(), std::size_t{4});
  CHECK(!s.empty());
  CHECK(s.data() == v.data());
  CHECK_EQ(at(s, 0), 1);
  CHECK_EQ(at(s, 3), 4);
  CHECK(try_at(s, 4) == nullptr);
  CHECK(try_at(s, SIZE_MAX) == nullptr);
  at(s, 1) = 20;
  CHECK_EQ(v[1], 20);
  int sum = 0;
  for (int x : s) sum += x;
  CHECK_EQ(sum, 28);

  Span<const int> cs = s;
  CHECK_EQ(cs.size(), std::size_t{4});
  CHECK_EQ(at(cs, 1), 20);

  std::string str = "hello";
  Span<const char> text(str);
  CHECK_EQ(text.size(), std::size_t{5});
  std::string_view sv = "abc";
  Span<const char> view(sv);
  CHECK_EQ(view.size(), std::size_t{3});
  int arr[3] = {7, 8, 9};
  Span<int> from_array(arr);
  CHECK_EQ(from_array.size(), std::size_t{3});

  Span<int> empty;
  CHECK(empty.empty());
  CHECK(try_at(empty, 0) == nullptr);
}

TEST(span_subspan) {
  std::vector<int> v{0, 1, 2, 3, 4};
  Span<int> s(v);
  auto mid = try_subspan(s, 1, 3);
  CHECK(mid.has_value());
  CHECK_EQ(mid->size(), std::size_t{3});
  CHECK_EQ(at(*mid, 0), 1);
  CHECK_EQ(at(*mid, 2), 3);
  CHECK(try_subspan(s, 5, 0).has_value());
  CHECK(!try_subspan(s, 6, 0));
  CHECK(!try_subspan(s, 2, 4));
  CHECK(!try_subspan(s, 1, SIZE_MAX));
  CHECK(!try_subspan(s, SIZE_MAX, 1));
  CHECK_EQ(subspan(s, 0, 5).size(), std::size_t{5});
  CHECK(subspan(s, 5, 0).empty());
}

TEST(span_copy) {
  std::vector<int> src{1, 2, 3};
  std::vector<int> dst(5, 0);
  Span<int> d(dst);
  Span<const int> s(src);
  CHECK(try_copy(d, s));
  CHECK_EQ(dst[0], 1);
  CHECK_EQ(dst[2], 3);
  CHECK_EQ(dst[3], 0);

  std::vector<int> small(2, 9);
  Span<int> sd(small);
  CHECK(!try_copy(sd, s));
  CHECK_EQ(small[0], 9);
  CHECK_EQ(small[1], 9);

  Span<int> none;
  CHECK(try_copy(d, Span<const int>(none)));

  // Overlapping ranges inside one buffer.
  std::vector<int> buf{1, 2, 3, 4, 5};
  Span<int> all(buf);
  auto front = try_subspan(all, 0, 4);
  auto back = try_subspan(all, 1, 4);
  CHECK(front && back);
  CHECK(try_copy(*back, Span<const int>(*front)));
  CHECK_EQ(buf[1], 1);
  CHECK_EQ(buf[4], 4);

  copy(d, s);
  CHECK_EQ(dst[1], 2);
}

namespace {
struct Widget {
  explicit Widget(int v, int *dtor_count = nullptr) : value(v), dtors(dtor_count) {}
  ~Widget() {
    if (dtors) ++*dtors;
  }
  int value;
  int *dtors;
};
}  // namespace

TEST(handle_resolve_and_stale) {
  int dtors = 0;  // declared first: the table's widgets write to it when they die
  HandleTable<Widget> table;
  Handle<Widget> a = table.insert(std::make_unique<Widget>(1, &dtors));
  Handle<Widget> b = table.insert(std::make_unique<Widget>(2, &dtors));
  CHECK(a.valid());
  CHECK(b.valid());
  CHECK(a != b);
  CHECK_EQ(table.size(), std::size_t{2});
  CHECK(table.resolve(a) != nullptr);
  CHECK_EQ(table.resolve(a)->value, 1);
  CHECK_EQ(table.resolve(b)->value, 2);

  CHECK(table.destroy(a));
  CHECK_EQ(dtors, 1);
  CHECK(table.resolve(a) == nullptr);
  CHECK(!table.destroy(a));
  CHECK_EQ(dtors, 1);
  CHECK_EQ(table.size(), std::size_t{1});

  // The slot is reused with a new generation; the old handle stays stale.
  Handle<Widget> c = table.insert(std::make_unique<Widget>(3, &dtors));
  CHECK_EQ(c.index, a.index);
  CHECK(c.generation != a.generation);
  CHECK(table.resolve(a) == nullptr);
  CHECK_EQ(table.resolve(c)->value, 3);
  CHECK_EQ(table.resolve(b)->value, 2);
}

TEST(handle_invalid) {
  HandleTable<Widget> table;
  CHECK(table.resolve(Handle<Widget>{}) == nullptr);
  CHECK(!table.destroy(Handle<Widget>{}));
  CHECK(table.resolve(Handle<Widget>{7, 1}) == nullptr);
  CHECK(!table.insert(nullptr).valid());
  Handle<Widget> h = table.insert(std::make_unique<Widget>(1));
  CHECK(table.resolve(Handle<Widget>{h.index, h.generation + 1}) == nullptr);
  CHECK(table.resolve(Handle<Widget>{h.index + 1, h.generation}) == nullptr);
  CHECK(table.resolve(Handle<Widget>{h.index, 0}) == nullptr);
}

TEST(handle_value_round_trip) {
  Handle<Widget> h{12, 345};
  CHECK(Handle<Widget>::from_value(h.value()) == h);
  CHECK(Handle<Widget>::from_value(0) == Handle<Widget>{});
#if INTPTR_MAX >= INT64_MAX
  CHECK(Handle<Widget>::from_context(h.to_context()) == h);
#endif
}

namespace {
struct SelfWatcher {
  HandleTable<SelfWatcher> *table = nullptr;
  Handle<SelfWatcher> self;
  bool *saw_stale = nullptr;
  ~SelfWatcher() {
    if (saw_stale) *saw_stale = table->resolve(self) == nullptr;
  }
};
}  // namespace

TEST(handle_destructor_sees_stale_handle) {
  HandleTable<SelfWatcher> table;
  bool saw_stale = false;
  auto obj = std::make_unique<SelfWatcher>();
  obj->table = &table;
  obj->saw_stale = &saw_stale;
  SelfWatcher *raw = obj.get();
  raw->self = table.insert(std::move(obj));
  CHECK(table.destroy(raw->self));
  CHECK(saw_stale);
}

namespace {
struct CountingDelete {
  int *count;
  void operator()(Widget *w) const {
    ++*count;
    delete w;
  }
};
}  // namespace

TEST(owned_deleter_and_borrow) {
  int deleted = 0;
  {
    Owned<Widget, CountingDelete> owner(new Widget(5), CountingDelete{&deleted});
    CHECK(owner);
    CHECK_EQ(owner->value, 5);
    Borrow<Widget> b = owner.borrow();
    CHECK(b.alive());
    CHECK_EQ(b->value, 5);
    CHECK_EQ((*b).value, 5);
    CHECK(b.get() == owner.get());
    CHECK_EQ(deleted, 0);
  }
  CHECK_EQ(deleted, 1);
}

TEST(owned_borrow_expires) {
  Owned<Widget> owner(new Widget(1));
  Borrow<Widget> b = owner.borrow();
  CHECK(b.alive());
  owner.reset();
  CHECK(!owner);
  CHECK(!b.alive());

  Owned<Widget> second(new Widget(2));
  Borrow<Widget> b2 = second.borrow();
  Owned<Widget> moved = std::move(second);
  CHECK(b2.alive());  // the object did not move
  CHECK_EQ(b2->value, 2);
  second.reset();
  CHECK(b2.alive());
  moved.reset(new Widget(3));
  CHECK(!b2.alive());

  Owned<Widget> third(new Widget(4));
  Borrow<Widget> b3 = third.borrow();
  std::unique_ptr<Widget> taken(third.release());
  CHECK(!b3.alive());
  CHECK_EQ(taken->value, 4);

  Widget stack_value(6);
  Borrow<Widget> plain(stack_value);
  CHECK(plain.alive());
  CHECK_EQ(plain->value, 6);
}

TEST(mutex_basics) {
  Mutex mu;
  mu.lock();
  bool other_got_it = true;
  std::thread t([&] {
    other_got_it = mu.try_lock();
    if (other_got_it) mu.unlock();
  });
  t.join();
  CHECK(!other_got_it);
  mu.unlock();
  CHECK(mu.try_lock());
  mu.unlock();
  {
    MutexLock lock(mu);
    bool other_got_it_while_locked = true;
    std::thread t2([&] { other_got_it_while_locked = mu.try_lock(); });
    t2.join();
    CHECK(!other_got_it_while_locked);
  }
  CHECK(mu.try_lock());
  mu.unlock();
}

TEST(guarded_counts_across_threads) {
  Guarded<int> counter(0);
  std::vector<std::thread> threads;
  for (int i = 0; i < 4; ++i) {
    threads.emplace_back([&counter] {
      for (int n = 0; n < 1000; ++n) counter.with([](int &v) { ++v; });
    });
  }
  for (auto &t : threads) t.join();
  CHECK_EQ(counter.with([](int &v) { return v; }), 4000);

  Guarded<std::vector<int>> list;
  std::size_t n = list.with([](std::vector<int> &v) {
    v.push_back(1);
    v.push_back(2);
    return v.size();
  });
  CHECK_EQ(n, std::size_t{2});
  const Guarded<std::vector<int>> &view = list;
  CHECK_EQ(view.with([](const std::vector<int> &v) { return v.size(); }), std::size_t{2});
}

TEST(thread_role) {
  ThreadRole role;
  CHECK(!role.on_role_thread());
  role.bind_current();
  CHECK(role.on_role_thread());
  role.assert_held();
  bool other = true;
  std::thread t([&] { other = role.on_role_thread(); });
  t.join();
  CHECK(!other);
}

static int first_of(const int *p) {
  // SAFETY: test only; the caller passes a pointer to at least one int.
  TUREEN_UNSAFE_BEGIN("marker expands and compiles");
  int v = p[0];
  TUREEN_UNSAFE_END();
  return v;
}

TEST(unsafe_marker_compiles) {
  int x = 42;
  CHECK_EQ(first_of(&x), 42);
}

// The GTK PAL pattern (src/pal/linux/pal_gtk.cpp): the registry owns the
// windows, callbacks get the handle as user_data, and a late callback after
// the window is destroyed finds nothing.
namespace {
struct FakeGtkWindow;
using FakeRegistry = tureen::gtk::WindowRegistry<FakeGtkWindow>;
struct FakeGtkWindow {
  Handle<FakeGtkWindow> self;
  FakeRegistry *registry = nullptr;
  int events = 0;
  bool *saw_stale = nullptr;
  ~FakeGtkWindow() {
    if (saw_stale) *saw_stale = registry->get(self) == nullptr && registry->find(this) == nullptr;
  }
};

// A signal handler: does nothing if the window is gone.
bool fake_signal(FakeRegistry &registry, void *ctx) {
  FakeGtkWindow *w = registry.from_context(ctx);
  if (!w) return false;
  w->events++;
  return true;
}

// The "destroy" handler: destroys the window from inside its own callback.
void fake_destroy(FakeRegistry &registry, void *ctx) {
  if (FakeGtkWindow *w = registry.from_context(ctx)) registry.destroy(w->self);
}
}  // namespace

TEST(gtk_window_registry_rejects_stale_handles) {
  bool saw_stale = false;  // declared first: a window's destructor writes to it
  FakeRegistry registry;
  auto id = registry.adopt(std::make_unique<FakeGtkWindow>());
  FakeGtkWindow *w = registry.get(id);
  CHECK(w != nullptr);
  w->self = id;
  w->registry = &registry;
  w->saw_stale = &saw_stale;
  CHECK(registry.find(w) == w);
  CHECK(registry.find(nullptr) == nullptr);
  CHECK_EQ(registry.size(), std::size_t{1});
#if INTPTR_MAX >= INT64_MAX
  void *ctx = id.to_context();
  CHECK(fake_signal(registry, ctx));
  CHECK_EQ(w->events, 1);
  fake_destroy(registry, ctx);
  CHECK(saw_stale);
  CHECK_EQ(registry.size(), std::size_t{0});
  // Late signals, idle and timer payloads keep the old handle: rejected.
  CHECK(!fake_signal(registry, ctx));
  fake_destroy(registry, ctx);
  CHECK(registry.from_context(nullptr) == nullptr);

  // A new window may reuse the slot; the old handle stays stale.
  auto id2 = registry.adopt(std::make_unique<FakeGtkWindow>());
  CHECK(id2.valid());
  CHECK_EQ(id2.index, id.index);
  CHECK(id2 != id);
  CHECK(registry.get(id) == nullptr);
  CHECK(!fake_signal(registry, ctx));
  CHECK(fake_signal(registry, id2.to_context()));
  CHECK(registry.destroy(id2));
  CHECK(!registry.destroy(id2));
#else
  CHECK(registry.destroy(id));
  CHECK(saw_stale);
  CHECK(registry.get(id) == nullptr);
#endif
  CHECK(!registry.adopt(nullptr).valid());
}

// An in-flight GTK operation (dialog, popup, clipboard read) as the PAL
// modules hold it in tureen::gtk::AsyncOps.
struct FakeAsyncOp {
  int *destroyed;
  int value = 0;
  explicit FakeAsyncOp(int *d, int v = 0) : destroyed(d), value(v) {}
  ~FakeAsyncOp() { ++*destroyed; }
};

TEST(async_ops_take_once) {
  int destroyed = 0;
  tureen::gtk::AsyncOps<FakeAsyncOp> table;
  auto id = table.start(std::make_unique<FakeAsyncOp>(&destroyed, 7));
  CHECK(id.valid());
  CHECK_EQ(table.size(), std::size_t{1});
  CHECK(table.get(id) != nullptr);
  CHECK_EQ(table.get(id)->value, 7);

  // The completing callback takes the owner; the id is stale at once.
  std::unique_ptr<FakeAsyncOp> op = table.take(id);
  CHECK(op != nullptr);
  CHECK_EQ(table.size(), std::size_t{0});
  CHECK(table.get(id) == nullptr);
  CHECK_EQ(destroyed, 0);
  // A second callback for the same operation (cancel after response, a
  // window close after the dialog answered) finds nothing.
  CHECK(table.take(id) == nullptr);
  op.reset();
  CHECK_EQ(destroyed, 1);

  CHECK(!table.start(nullptr).valid());
  CHECK(table.take({}) == nullptr);
}

TEST(async_ops_stale_handle_after_reuse) {
  int destroyed = 0;
  tureen::gtk::AsyncOps<FakeAsyncOp> table;
  auto first = table.start(std::make_unique<FakeAsyncOp>(&destroyed, 1));
  CHECK(table.take(first) != nullptr);
  auto second = table.start(std::make_unique<FakeAsyncOp>(&destroyed, 2));
  CHECK_EQ(second.index, first.index);  // the slot is reused
  CHECK(second != first);
  // A late callback for the first operation must not reach the second.
  CHECK(table.get(first) == nullptr);
  CHECK(table.take(first) == nullptr);
  CHECK_EQ(table.get(second)->value, 2);
#if INTPTR_MAX >= INT64_MAX
  CHECK(table.from_context(first.to_context()) == nullptr);
  CHECK(table.from_context(second.to_context()) != nullptr);
  CHECK(table.from_context(nullptr) == nullptr);
#endif
}

TEST(async_ops_completion_starts_another) {
  int destroyed = 0;
  tureen::gtk::AsyncOps<FakeAsyncOp> table;
  auto id = table.start(std::make_unique<FakeAsyncOp>(&destroyed, 1));
  std::unique_ptr<FakeAsyncOp> op = table.take(id);
  // A completion may start new operations, which can grow the table; the
  // taken operation is no longer in it, so it stays valid.
  std::vector<tureen::gtk::AsyncOps<FakeAsyncOp>::Id> more;
  for (int i = 0; i < 64; i++) more.push_back(table.start(std::make_unique<FakeAsyncOp>(&destroyed, i)));
  CHECK_EQ(op->value, 1);
  CHECK_EQ(table.size(), std::size_t{64});
  for (const auto &m : more) CHECK(table.get(m) != nullptr);
  // The first new operation reuses the slot with a new generation.
  CHECK_EQ(more.front().index, id.index);
  CHECK(table.get(id) == nullptr);
  CHECK(table.take(id) == nullptr);
}

TEST(async_ops_free_leftovers) {
  // An operation whose callback never runs (the app quits with a dialog
  // open) is freed with its table, not leaked.
  int destroyed = 0;
  {
    tureen::gtk::AsyncOps<FakeAsyncOp> table;
    table.start(std::make_unique<FakeAsyncOp>(&destroyed));
    table.start(std::make_unique<FakeAsyncOp>(&destroyed));
    CHECK_EQ(destroyed, 0);
  }
  CHECK_EQ(destroyed, 2);
}

namespace {
struct AbiSeen {
  int calls = 0;
  int status = 0;
  std::string text;
};
void abi_done(void *ctx, int status, const char *text) {
  auto *seen = static_cast<AbiSeen *>(ctx);
  seen->calls++;
  seen->status = status;
  seen->text = text;
}
}  // namespace

TEST(abi_callback_passes_context_back) {
  AbiSeen seen;
  tureen::gtk::AbiCallback<void (*)(void *, int, const char *)> cb{abi_done, &seen};
  cb(3, "picked");
  CHECK_EQ(seen.calls, 1);
  CHECK_EQ(seen.status, 3);
  CHECK(seen.text == "picked");
  tureen::gtk::AbiCallback<void (*)(void *, int, const char *)> none;
  none(1, "ignored");  // no function: nothing runs
  CHECK_EQ(seen.calls, 1);
}

TEST_MAIN
