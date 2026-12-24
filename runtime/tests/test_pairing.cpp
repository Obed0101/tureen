#include "check.h"
#include "protocol.h"
using namespace tureen::pairing;
TEST(offer_lifetime_and_proof) {
  Offer o{std::string(64,'a'),std::string(32,'b'),"127.0.0.1:44","org.example.test",200};
  CHECK(parse_offer(o.encode(),80)); CHECK(!parse_offer(o.encode(),79)); CHECK(!parse_offer(o.encode(),200));
  Invitation i(o); CHECK(!i.consume("wrong",199)); CHECK(i.consume(o.secret,199)); CHECK(!i.consume(o.secret,199));
  Invitation j(o); CHECK(!j.consume(o.secret,200));
  o.endpoint="192.0.2.2:65535";
  CHECK(parse_offer(o.encode(),100));
  for(auto ep:{"localhost:0","192.0.2.2:65536","0.0.0.0:1","192.0.2.2:5x","192.0.2.2:","192.0.2.2:0"}) {
    o.endpoint=ep; CHECK(!parse_offer(o.encode(),100));
  }
}
int main(){return check::run_all();}
