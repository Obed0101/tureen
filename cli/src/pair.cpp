#include <algorithm>
#include <array>
#include <cstring>
#include "common.h"
#include "manifest.h"
#include "channel.h"
#include "protocol.h"
#include "pack.h"
#include <blake3.h>
#include <qrcodegen/qrcodegen.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <dirent.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <arpa/inet.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
#include <atomic>
#include <chrono>
#include <iostream>
#include <map>
#include <set>
#include <thread>

namespace tureen::cli {
using namespace pairing;
namespace {
struct FD { int n; ~FD(){if(n>=0)close(n);} };
bool qr(const std::string &text){
  std::array<uint8_t,qrcodegen_BUFFER_LEN_MAX> tmp{}, code{};
  if(!qrcodegen_encodeText(text.c_str(),tmp.data(),code.data(),qrcodegen_Ecc_LOW,1,40,qrcodegen_Mask_AUTO,true)) return false;
  int n=qrcodegen_getSize(code.data());
  for(int y=-4;y<n+4;y+=2){std::cout<<"\033[97;40m";for(int x=-4;x<n+4;x++){
    auto dark=[&](int j){return x>=0&&x<n&&j>=0&&j<n&&qrcodegen_getModule(code.data(),x,j);};
    std::cout<<(dark(y)?(dark(y+1)?" ":"▄"):(dark(y+1)?"▀":"█"));
  } std::cout<<"\033[0m\n";} return true;
}
struct Reverse {
  std::string port;
  ~Reverse(){if(!port.empty()){std::string out;run_capture({"adb","-d","reverse","--remove",port},out,3000);}}
};
std::string lan_endpoint(){
  ifaddrs *interfaces=nullptr; std::string ep;
  if(getifaddrs(&interfaces)!=0)return ep;
  for(auto i=interfaces;i;i=i->ifa_next){
    if(!i->ifa_addr||i->ifa_addr->sa_family!=AF_INET||!(i->ifa_flags&IFF_UP)||(i->ifa_flags&IFF_LOOPBACK))continue;
    std::array<char,INET_ADDRSTRLEN> ip{};
    sockaddr_in addr{};
    std::memcpy(&addr,i->ifa_addr,sizeof addr);
    if(inet_ntop(AF_INET,&addr.sin_addr,ip.data(),INET_ADDRSTRLEN)){ep=std::string(ip.data())+":47100";break;}
  }
  freeifaddrs(interfaces);return ep;
}
int invite(const Args &args,const std::string &project,const std::string &scope){
  bool usb=args.has("--usb"); std::string ep=args.get("--bind").value_or(usb?"127.0.0.1:47100":lan_endpoint());
  if(!valid_endpoint(ep)||(usb&&ep.rfind("127.0.0.1:",0)!=0)) {
    std::cerr<<"Select a local IPv4 address with --bind IPv4:port (loopback for USB)\n";return kUsage;}
  std::string err; auto id=identity("host",err); if(!id){std::cerr<<err<<"\n";return kEnvironment;}
  FD server{tcp(ep,true)}; if(server.n<0) return kNetwork;
  auto port=ep.substr(ep.find(':')+1); Reverse rev;
  if(usb){std::string p="tcp:"+port,out;
    if(run_capture({"adb","-d","reverse","--no-rebind",p,p},out,5000)!=0){std::cerr<<"adb reverse failed\n";return kEnvironment;} rev.port=p;}
  auto ad=std::make_unique<Advertisement>(std::stoi(port),!usb && ep.rfind("127.",0)!=0);
  Offer o{id->pin,random_id(),ep,project,time(nullptr)+120}; if(o.secret.empty())return kFailure;
  Invitation token(o);
  if(args.has("--payload")) std::cout<<o.encode()<<std::endl;
  else if(!isatty(STDOUT_FILENO)||!qr(o.encode())){std::cerr<<"QR needs a terminal; --payload explicitly exports the one-time offer\n";return kUsage;}
  std::cout.flush(); pollfd p{server.n,POLLIN,0};
  auto end=std::chrono::steady_clock::now()+std::chrono::seconds(120);
  for(int tries=0;tries<8 && time(nullptr)<o.expires && std::chrono::steady_clock::now()<end;tries++){
    if(poll(&p,1,static_cast<int>(std::clamp<int64_t>((o.expires-time(nullptr))*1000,0,120000)))<=0)break;
    FD fd{accept4(server.n,nullptr,nullptr,SOCK_CLOEXEC)}; if(fd.n<0)continue;
    timeout(fd.n,4); auto c=handshake(*id,fd.n,true,[](const auto&){return true;}); std::string s;
    if(!c||!c->receive(s,32)||!token.consume(s,time(nullptr)))continue;
    close(server.n);server.n=-1;ad.reset();
    if(!confirm("Pair device "+c->pin+" with "+project)||time(nullptr)>=o.expires)return kConfirmation;
    if(!grant("host",scope,c->pin))return kPermission;
    return c->send("paired")?0:kNetwork;
  }return kVerification;
}
struct Snapshot { std::vector<pack::Input> files; std::map<std::string,std::pair<int64_t,int64_t>> stamps;
  size_t size=0; };
bool gather(int dir,std::string prefix,Snapshot &snap,bool contents,int depth=0){
  if(depth>32)return false;
  // A new open description has its own directory offset. Keep the original
  // directory pinned across revisions rather than resolving its path again.
  FD scan{openat(dir,".",O_RDONLY|O_DIRECTORY|O_CLOEXEC)};if(scan.n<0)return false;
  std::unique_ptr<DIR,int(*)(DIR*)> d(fdopendir(scan.n),closedir); if(!d)return false;
  scan.n=-1;
  while(auto e=readdir(d.get())){
    std::string n=&e->d_name[0];if(n[0]=='.'||n=="node_modules")continue;
    FD f{openat(dir,n.c_str(),O_NOFOLLOW|O_NONBLOCK|O_RDONLY|O_CLOEXEC)};struct stat st{};
    if(f.n<0||fstat(f.n,&st)!=0)return false;
    if(S_ISDIR(st.st_mode)){if(!gather(f.n,prefix+n+"/",snap,contents,depth+1))return false;continue;}
    if(!S_ISREG(st.st_mode)||st.st_size<0||size_t(st.st_size)>(12u<<20)-snap.size||snap.stamps.size()>=4096)return false;
    snap.size+=st.st_size; auto path=prefix+n;
    snap.stamps[path]={st.st_mtim.tv_sec*1000000000LL+st.st_mtim.tv_nsec,st.st_size};
    if(!contents)continue;
    std::string data(st.st_size,'\0');size_t off=0;
    while(off<data.size()){auto got=read(f.n,&data[off],data.size()-off);if(got<=0)return false;off+=got;}
    blake3_hasher h;blake3_hasher_init(&h);blake3_hasher_update(&h,data.data(),data.size());
    std::array<uint8_t,32> digest{};
    blake3_hasher_finalize(&h,digest.data(),digest.size());
    std::string hash(digest.begin(),digest.end());
    snap.files.push_back({path,pack::Encoding::Stored,std::move(data),off,std::move(hash)});
  }return true;
}
struct Revision {std::string bytes;int64_t seq;};
void session(Identity id,std::string ep,std::string project,std::string scope,std::shared_ptr<const Revision> *latest,
             const std::atomic<bool> *stop){
  while(!stop->load()){
    FD fd{tcp(ep,false)};auto c=handshake(id,fd.n,false,[&](const auto &pin){return trusted("host",scope,pin);});
    if(!c){usleep(500000);continue;}
    auto &channel=*c;
    timeout(fd.n,20);
    if(channel.send(project)){int64_t seq=0; auto last=std::chrono::steady_clock::now();
      while(!stop->load() && trusted("host",scope,channel.pin)){
        auto rev=std::atomic_load(latest);std::string ack;
        if(rev && seq!=rev->seq){
          seq=rev->seq;auto s=std::to_string(seq);
          if(!channel.send(s)||!channel.send(rev->bytes)||!channel.receive(ack,64)||ack!=s)break;
          printf("applied dev_%s %lld\n",channel.pin.c_str(),static_cast<long long>(seq));fflush(stdout);
          last=std::chrono::steady_clock::now();
        }else if(std::chrono::steady_clock::now()-last>std::chrono::seconds(1)){
          if(!channel.send("ping")||!channel.receive(ack,4)||ack!="pong")break;
          last=std::chrono::steady_clock::now();
        }else usleep(10000);
      }
      if(!trusted("host",scope,channel.pin)) {channel.send("revoked");return;}
    }
    usleep(500000);
  }
}
}
int pair_main(const std::string &cmd,const std::vector<std::string>&argv){
  std::vector<std::string> flags{"--help"}, values{"--project"};
  if (cmd == "pair") {
    flags.insert(flags.end(), {"--usb", "--payload"});
    values.push_back("--bind");
  } else if (cmd == "devices") {
    flags.insert(flags.end(), {"--json", "--discover"});
  } else if (cmd == "dev") {
    values.push_back("--devices");
  }
  std::string err;auto a=parse_args(argv,flags,values,err);
  if(!a){std::cerr<<err<<"\n";return kUsage;}
  if(a->has("--help")){std::cout<<"pair [--bind IPv4:port | --usb] [--payload]; devices [--json | --discover]; unpair dev_PIN; dev --devices IPv4:port,...\n";return 0;}
  if ((cmd != "unpair" && !a->positional.empty()) || (a->has("--discover") && a->has("--json"))) return kUsage;
  Error e;auto dir=project_from(*a,e);if(!dir)return report(e,a->has("--json"));
  auto text=read_file(*dir+"/tureen.json");auto m=text?parse_manifest(*text,err):std::nullopt;if(!m)return kConfig;
  auto project=m->app.id;auto scope=*dir+"\n"+project;
  if(cmd=="pair")return invite(*a,project,scope);
  if(cmd=="devices"){
    if(a->has("--discover")) {
      // Keep Avahi's escaped, parsable records intact. Never render remote TXT as terminal control.
      std::string out;int rc=run_capture({"avahi-browse","-rtp","_tureen._tcp"},out,5000);
      if(rc!=0)return kEnvironment;
      for(unsigned char ch:out) if(ch=='\n'||(ch>=32&&ch<127))std::cout<<ch;
      return 0;
    }
    auto devices=json::Value::array();for(auto &s:peers("host",scope)){auto v=json::Value::object();
      v.set("id",json::Value::string("dev_"+s));v.set("paired",json::Value::boolean(true));devices.push(v);}
    auto v=json::Value::object();v.set("devices",devices);std::cout<<json::write(v)<<"\n";return 0;
  }
  if(cmd=="unpair"){
    if(a->positional.size()!=1||a->positional[0].rfind("dev_",0)!=0)return kUsage;
    auto p=a->positional[0].substr(4);if(!valid_pin(p)||!confirm("Unpair "+p+" from "+project))return kConfirmation;
    return revoke("host",scope,p)?0:kFailure;
  }
  const auto devices=a->get("--devices");
  if(!devices||m->frontend.root=="."||m->frontend.dev_server=="vite"||!m->frontend.dev_url.empty()){
    std::cerr<<"Remote static preview requires a dedicated frontend.root and --devices IPv4:port,...\n";return kConfig;}
  const auto &endpoints=*devices;std::set<std::string> eps;
  for(size_t pos=0;;){auto comma=endpoints.find(',',pos); auto ep=endpoints.substr(pos,comma-pos);
    if(!valid_endpoint(ep)||eps.size()>=16||!eps.insert(ep).second)return kUsage;
    if(comma==endpoints.npos)break;
    pos=comma+1;}
  auto id=identity("host",err);if(!id){std::cerr<<err<<"\n";return kEnvironment;}
  auto root=real_path(*dir+"/"+m->frontend.root);if(!root||root->rfind(*dir+"/",0)!=0)return kConfig;
  FD fd{open(root->c_str(),O_NOFOLLOW|O_DIRECTORY|O_RDONLY|O_CLOEXEC)};
  if(fd.n<0)return kConfig;
  std::shared_ptr<const Revision> latest;decltype(Snapshot::stamps) prev; int64_t seq=0;
  std::vector<std::thread> workers;std::atomic<bool> stop{false};
  for(;;){Snapshot scan;
    if(!gather(fd.n,"",scan,false)){std::cerr<<"Invalid public asset directory\n";break;}
    if(!seq||prev!=scan.stamps){
      Snapshot full;if(!gather(fd.n,"",full,true)){usleep(50000);continue;}
      auto bytes=pack::write(project,std::move(full.files),err);if(!bytes||bytes->size()>(16u<<20)){std::cerr<<"Invalid asset pack\n";break;}
      prev=std::move(full.stamps);std::shared_ptr<const Revision> next=std::make_shared<Revision>(Revision{std::move(*bytes),++seq});
      std::atomic_store(&latest,next);
      if(workers.empty())for(auto &ep:eps)workers.emplace_back(session,*id,ep,project,scope,&latest,&stop);
    }
    usleep(50000);
  }
  stop.store(true);for(auto &worker:workers)worker.join();
  return kConfig;
}
}
