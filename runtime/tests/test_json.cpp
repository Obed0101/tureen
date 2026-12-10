#include "check.h"
#include "json.h"

using namespace tureen::json;

static bool ok(const char *s) { return parse(s).ok(); }

TEST(valid_documents) {
  CHECK(ok("null"));
  CHECK(ok(" {\"a\":[1,2.5,-3e10,true,false,null,\"x\"]} "));
  CHECK(ok("\"\\u00e9\\ud83d\\ude00\""));
  CHECK(ok("0"));
  CHECK(ok("-0.0e+1"));
}

TEST(invalid_documents) {
  const char *bad[] = {"", " ", "{", "[1,]", "{\"a\":1,}", "01", "1.", ".5", "+1", "tru", "\"\\x\"",
                       "\"\x01\"", "\"\\ud800\"", "\"\\udc00\"", "[1] 2", "{'a':1}", "NaN", "\"\xc0\xaf\"",
                       "\"\xed\xa0\x80\"", "\"\xf4\x90\x80\x80\""};
  for (const char *b : bad) {
    if (parse(b).ok()) std::fprintf(stderr, "accepted: %s\n", b);
    CHECK(!parse(b).ok());
  }
}

TEST(limits) {
  std::string deep(64, '[');
  deep += std::string(64, ']');
  CHECK(parse(deep).ok());
  std::string deeper(65, '[');
  deeper += std::string(65, ']');
  CHECK(parse(deeper).error == ParseError::TooDeep);
  Limits small;
  small.max_bytes = 4;
  CHECK(parse("[1,2]", small).error == ParseError::TooLarge);
}

TEST(duplicate_keys) {
  CHECK(parse("{\"a\":1,\"a\":2}").error == ParseError::DuplicateKey);
  std::string big = "{";
  for (int i = 0; i < 40; i++) big += "\"k" + std::to_string(i) + "\":" + std::to_string(i) + ",";
  CHECK(parse(big + "\"k7\":0}").error == ParseError::DuplicateKey);
  CHECK(parse(big + "\"z\":0}").ok());
}

TEST(integers) {
  CHECK(parse("9007199254740991").value.as_int() == 9007199254740991LL);
  CHECK(!parse("9007199254740992").value.as_int());
  CHECK(!parse("1.0").value.as_int());
  CHECK(!parse("1e2").value.as_int());
  CHECK(parse("-5").value.as_int() == -5);
  CHECK(!parse("\"5\"").value.as_int());
}

TEST(round_trip) {
  const char *docs[] = {"{\"a\":[1,2.5,true,null],\"b\":{\"c\":\"\\u0001\\\"\\\\\"}}", "[]", "{}", "\"\xe2\x80\xa8\""};
  for (const char *d : docs) {
    auto p = parse(d);
    CHECK(p.ok());
    std::string once = write(p.value);
    auto q = parse(once);
    CHECK(q.ok());
    CHECK_EQ(write(q.value), once);
  }
  CHECK_EQ(write(parse("\"\xe2\x80\xa8\"").value), std::string("\"\\u2028\""));
}

TEST(builders) {
  Value o = Value::object();
  o.set("n", Value::number(42));
  o.set("s", Value::string("a\"b"));
  Value a = Value::array();
  a.push(Value::boolean(true));
  a.push(Value::null());
  o.set("a", a);
  CHECK_EQ(write(o), std::string("{\"n\":42,\"s\":\"a\\\"b\",\"a\":[true,null]}"));
  CHECK(o.get("n") && o.get("n")->as_int() == 42);
  CHECK(!o.get("missing"));
}

TEST_MAIN
