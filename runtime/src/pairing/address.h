#pragma once
#include <arpa/inet.h>
#include <charconv>
#include <string>
namespace tureen::pairing {
inline bool address(const std::string &s, sockaddr_in &a) {
  auto i=s.find(':');
  if(i==s.npos || s.size()>21 || s.find('\0')!=s.npos) return false;
  unsigned port=0;
  auto p=std::from_chars(s.data()+i+1,s.data()+s.size(),port);
  a.sin_family=AF_INET; a.sin_port=htons(port);
  return p.ec==std::errc{} && p.ptr==s.data()+s.size() && port && port<=65535 &&
    inet_pton(AF_INET,s.substr(0,i).c_str(),&a.sin_addr)==1 &&
    a.sin_addr.s_addr && ntohl(a.sin_addr.s_addr)<0xe0000000;
}
}
