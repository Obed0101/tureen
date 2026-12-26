#include "protocol.h"
#include "address.h"
#include "../safety/unsafe.h"
#include <openssl/crypto.h>
#include <openssl/rand.h>
#include <sys/prctl.h>
#include <sys/wait.h>
#include <unistd.h>
#include <poll.h>
#include <fcntl.h>
#include <algorithm>
#include <array>
#include <string_view>
#include <iostream>

namespace tureen::pairing {
bool Invitation::consume(const std::string &proof,int64_t now) {
  if(used_||now>=offer_.expires||proof.size()!=offer_.secret.size()||
     CRYPTO_memcmp(proof.data(),offer_.secret.data(),proof.size())) return false;
  used_=true; return true;
}
std::string random_id() {
  std::array<unsigned char, 16> bytes;
  if (RAND_bytes(bytes.data(), static_cast<int>(bytes.size())) != 1) return {};
  std::string s; constexpr std::string_view h="0123456789abcdef";
  for(auto b:bytes){s+=h[b>>4];s+=h[b&15];} return s;
}
void timeout(int fd,int s) { timeval tv{s,0}; setsockopt(fd,SOL_SOCKET,SO_RCVTIMEO,&tv,sizeof tv);
  setsockopt(fd,SOL_SOCKET,SO_SNDTIMEO,&tv,sizeof tv); }
int tcp(const std::string &s,bool listener) {
  sockaddr_in a{}; if(!address(s,a)) return -1;
  int fd=socket(AF_INET,SOCK_STREAM|SOCK_CLOEXEC,0); if(fd<0) return -1;
  int yes=1; if(!listener)timeout(fd,4);
  // SAFETY: bind and connect borrow this live IPv4 address only during the
  // system call. Both receive the full sockaddr_in size and AF_INET family.
  TUREEN_UNSAFE_BEGIN("POSIX IPv4 socket address ABI");
  const auto *endpoint = reinterpret_cast<const sockaddr *>(&a);
  TUREEN_UNSAFE_END();
  if(listener){ setsockopt(fd,SOL_SOCKET,SO_REUSEADDR,&yes,sizeof yes);
    if(bind(fd,endpoint,sizeof a)==0 && listen(fd,8)==0) return fd;
  }else if(connect(fd,endpoint,sizeof a)==0) return fd;
  close(fd); return -1;
}
bool confirm(const std::string &prompt) {
  std::cerr<<prompt<<" — type yes: "<<std::flush;
  std::string answer; return std::getline(std::cin,answer) && answer=="yes";
}
Advertisement::Advertisement(int port,bool enabled) {
  if(!enabled) return;
  auto name=random_id(), service=std::to_string(port); if(name.empty()) return;
  int parent=getpid(); child_=fork();
  if(child_==0){prctl(PR_SET_PDEATHSIG,SIGTERM); if(getppid()!=parent) _exit(1);
    execlp("avahi-publish-service","avahi-publish-service",name.c_str(),"_tureen._tcp",service.c_str(),"v=1",(char*)nullptr);
    _exit(127);}
}
Advertisement::~Advertisement(){ if(child_>0){kill(child_,SIGTERM);waitpid(child_,nullptr,0);} }
}
