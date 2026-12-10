#include "protocol.h"
#include "json.h"
#include "address.h"

namespace tureen::pairing {
using json::Value;
static bool hex(const std::string &s, size_t n) {
  return s.size()==n && s.find_first_not_of("0123456789abcdef")==s.npos;
}
bool valid_pin(const std::string &s) { return hex(s,64); }
bool valid_endpoint(const std::string &s) { sockaddr_in a{}; return address(s,a); }
std::string Offer::encode() const {
  auto v=Value::object(); v.set("v",Value::number(1)); v.set("pin",Value::string(pin));
  v.set("secret",Value::string(secret)); v.set("address",Value::string(endpoint));
  v.set("project",Value::string(project)); v.set("expires",Value::number(expires)); return json::write(v);
}
std::optional<Offer> parse_offer(const std::string &s,int64_t now) {
  auto r=json::parse(s,{1024,3}); auto &v=r.value;
  auto str=[&](const char *k){ auto p=v.get(k); return p&&p->is_string()?p->text():std::string(); };
  if(!r.ok() || v.fields().size()!=6 || !v.get("v") || v.get("v")->as_int()!=1 || !v.get("expires")) return {};
  Offer o{str("pin"),str("secret"),str("address"),str("project"),v.get("expires")->as_int().value_or(0)};
  if(!valid_pin(o.pin)||!hex(o.secret,32)||!valid_endpoint(o.endpoint)||o.project.empty()||o.project.size()>200||
     o.project.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789._-")!=s.npos||
     now<0||o.expires<=now||o.expires-now>120) return {};
  return o;
}
}
