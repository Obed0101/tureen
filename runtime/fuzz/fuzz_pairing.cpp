#include "protocol.h"
extern "C" int LLVMFuzzerTestOneInput(const uint8_t *p,size_t n){
  if(n<=1024)tureen::pairing::parse_offer(std::string(reinterpret_cast<const char*>(p),n),100);
  return 0;
}
