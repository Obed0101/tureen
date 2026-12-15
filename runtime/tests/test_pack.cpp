// Asset pack format (Phase 5): round trip, determinism, lookup and the
// rejection of malformed or hostile packs.
#include "check.h"
#include "pack.h"

using namespace tureen;

namespace {

pack::Input in(std::string path, std::string data) {
  return {std::move(path), pack::Encoding::Stored, data, data.size(), std::string(32, 'h')};
}

std::string sample() {
  std::string err;
  auto p = pack::write("{\"app\":{}}", {in("index.html", "<p>hi</p>"), in("assets/a.js", "1"), in("b.css", "")}, err);
  return p.value_or("");
}

}  // namespace

TEST(round_trip_and_lookup) {
  std::string buf = sample();
  std::string err;
  auto p = pack::parse(buf, err);
  CHECK(p.has_value());
  if (!p) return;
  CHECK_EQ(p->manifest, std::string("{\"app\":{}}"));
  CHECK_EQ(p->entries.size(), size_t(3));
  CHECK_EQ(p->entries[0].path, std::string("assets/a.js"));  // sorted
  const pack::Entry *e = p->find("index.html");
  CHECK(e != nullptr);
  if (e) CHECK_EQ(std::string(p->stored(*e)), std::string("<p>hi</p>"));
  CHECK(p->find("missing.html") == nullptr);
  const pack::Entry *empty = p->find("b.css");
  CHECK(empty && empty->size == 0);
}

TEST(format2_plugin_registry) {
  std::string err;
  auto packed = pack::write_v2("{\"app\":{}}", "{\"plugins\":[{\"name\":\"echo\"}]}", {in("index.html", "x")}, err);
  CHECK(packed.has_value());
  if (!packed) return;
  CHECK_EQ((*packed)[8], char(2));
  auto p = pack::parse(*packed, err);
  CHECK(p.has_value());
  if (p) {
    CHECK_EQ(p->manifest, std::string("{\"app\":{}}"));
    CHECK_EQ(p->plugins, std::string("{\"plugins\":[{\"name\":\"echo\"}]}"));
    CHECK(p->find("index.html") != nullptr);
  }
  // Format 1 still parses as no plugins.
  auto v1 = sample();
  auto p1 = pack::parse(v1, err);
  CHECK(p1.has_value() && p1->plugins.empty());
  // Truncated/trailing corruption in the format-2 plugin blob fails.
  std::string cut = packed->substr(0, packed->size() - 3);
  CHECK(!pack::parse(cut, err).has_value());
}

TEST(deterministic_order) {
  std::string err;
  auto a = pack::write("m", {in("z", "1"), in("a", "2")}, err);
  auto b = pack::write("m", {in("a", "2"), in("z", "1")}, err);
  CHECK(a && b && *a == *b);
}

TEST(writer_rejects_bad_input) {
  std::string err;
  CHECK(!pack::write("m", {in("a", "1"), in("a", "2")}, err));
  for (const char *bad : {"", "/abs", "a/../b", "./a", "a//b", "a\\b", "c:x", "dir/"})
    CHECK(!pack::write("m", {in(bad, "1")}, err));
  pack::Input wrong = in("a", "123");
  wrong.size = 5;  // stored entries must keep their size
  CHECK(!pack::write("m", {wrong}, err));
}

TEST(parser_rejects_truncation_and_corruption) {
  std::string buf = sample();
  std::string err;
  for (size_t n = 0; n < buf.size(); n++) {
    // Every strict prefix that cuts the header or index must fail; prefixes
    // that only cut the data section fail on the bounds check.
    auto p = pack::parse(std::string_view(buf).substr(0, n), err);
    CHECK(!p.has_value());
  }
  std::string bad = buf;
  bad[0] = 'X';
  CHECK(!pack::parse(bad, err));
  bad = buf;
  bad[8] = 2;  // format version
  CHECK(!pack::parse(bad, err));
  // Entry count far larger than the buffer.
  bad = buf;
  bad[12] = bad[13] = bad[14] = static_cast<char>(0xff);
  CHECK(!pack::parse(bad, err));
}

TEST(parser_rejects_out_of_range_entries) {
  std::string err;
  auto good = pack::write("", {in("a", "abc")}, err);
  CHECK(good.has_value());
  if (!good) return;
  // Header 20 bytes, then u16 len, "a", u8 enc, u64 offset at 24.
  std::string bad = *good;
  bad[24] = 9;  // offset beyond the data section
  CHECK(!pack::parse(bad, err));
  bad = *good;
  bad[23] = 7;  // unknown encoding
  CHECK(!pack::parse(bad, err));
  bad = *good;
  bad[22] = '.';  // path "." is not allowed
  CHECK(!pack::parse(bad, err));
}

int main() { return check::run_all(); }
