#include "check.h"
#include "runtime.h"

using namespace tureen;

TEST(op_names) {
  CHECK(valid_op_name("app.version"));
  CHECK(valid_op_name("fs.read_text"));
  CHECK(valid_op_name("a.b.c2"));
  CHECK(!valid_op_name("app"));
  CHECK(!valid_op_name(".a.b"));
  CHECK(!valid_op_name("a..b"));
  CHECK(!valid_op_name("a.b."));
  CHECK(!valid_op_name("a.1b"));
  CHECK(!valid_op_name("a.b-c"));
  CHECK(!valid_op_name(std::string(129, 'a')));
}

TEST(asset_paths) {
  CHECK(normalize_asset_path("/") == std::optional<std::string>("/index.html"));
  CHECK(normalize_asset_path("/a/b.js") == std::optional<std::string>("/a/b.js"));
  CHECK(normalize_asset_path("/a//./b.js") == std::optional<std::string>("/a/b.js"));
  CHECK(normalize_asset_path("/docs/") == std::optional<std::string>("/docs/index.html"));
  CHECK(normalize_asset_path("/a%20b.txt") == std::optional<std::string>("/a b.txt"));
  CHECK(!normalize_asset_path("/../etc/passwd"));
  CHECK(!normalize_asset_path("/a/%2e%2e/b"));
  CHECK(!normalize_asset_path("/a%00b"));
  CHECK(!normalize_asset_path("/a%5cb"));
  CHECK(!normalize_asset_path("/a%zz"));
  CHECK(!normalize_asset_path("a.js"));
  CHECK(!normalize_asset_path("/%ff.js"));
}

TEST(app_urls) {
  std::string p, q;
  CHECK(split_app_url("tureen://app/index.html?x=1#frag", p, q));
  CHECK_EQ(p, std::string("/index.html"));
  CHECK_EQ(q, std::string("x=1"));
  CHECK(split_app_url("tureen://app/", p, q));
  CHECK_EQ(p, std::string("/"));
  CHECK(!split_app_url("tureen://other/index.html", p, q));
  CHECK(!split_app_url("tureen://app", p, q));
  CHECK(!split_app_url("https://app/x", p, q));
}

TEST(query) {
  CHECK(query_param("a=1&env=%7B%7D&b", "env") == std::optional<std::string>("{}"));
  CHECK(query_param("b", "b") == std::optional<std::string>(""));
  CHECK(!query_param("a=1", "b"));
  CHECK(!query_param("a=%4", "a"));
}

TEST(mime) {
  CHECK_EQ(std::string(mime_for_path("/a.js")), std::string("text/javascript"));
  CHECK_EQ(std::string(mime_for_path("/x.tar.gz")), std::string("application/octet-stream"));
  CHECK_EQ(std::string(mime_for_path("/dir.v2/file")), std::string("application/octet-stream"));
  CHECK_EQ(std::string(mime_for_path("/index.html")), std::string("text/html"));
}

TEST_MAIN
