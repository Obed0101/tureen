#pragma once
#include <arpa/inet.h>
#include <charconv>
#include <string>
namespace tureen::pairing {
inline bool address(const std::string &s, sockaddr_in &a) {
  auto i=s.find(':');
  if(i==s.npos || s.size()>21 || s.find('\0')!=s.npos) return false;
  unsigned port=0;
  const char *end = &s[s.size()];
  auto p = std::from_chars(&s[i + 1], end, port);
  if (p.ec != std::errc{} || p.ptr != end || port == 0 || port > 65535) return false;
  a.sin_family=AF_INET; a.sin_port=htons(static_cast<uint16_t>(port));
  return inet_pton(AF_INET,s.substr(0,i).c_str(),&a.sin_addr)==1 &&
    a.sin_addr.s_addr && ntohl(a.sin_addr.s_addr)<0xe0000000;
}
}
