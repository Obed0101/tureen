#include "channel.h"
#include "protocol.h"
#include "runtime.h"
#include "manifest.h"
#include "pack.h"
#include <sys/socket.h>
#include <sys/prctl.h>
#include <sys/wait.h>
#include <poll.h>
#include <unistd.h>
#include <signal.h>
#include <chrono>
#include <iostream>
#include <thread>
#include <charconv>

namespace tureen::pairing {
namespace {
struct FD {int n;~FD(){if(n>=0)close(n);}};
struct Preview {
  Runtime rt;
  std::string project, bytes;
  std::optional<pack::Pack> assets;
  Channel channel;
  int64_t seq=0;
  uint64_t window=0;
  bool update(std::string &s,int64_t n){
    std::string err; auto p=pack::parse(s,err); if(!p||p->manifest!=project||!p->find("index.html"))return false;
    bool css=assets&&assets->entries.size()==p->entries.size();
    for(auto &e:p->entries){
      if(e.encoding!=pack::Encoding::Stored)return false;
      auto old=assets?assets->find(e.path):nullptr;
      if(!old || (old->blake3!=e.blake3 && (e.path.size()<4||e.path.substr(e.path.size()-4)!=".css"))) css=false;
    }
    bytes.swap(s);assets=pack::parse(bytes,err);seq=n;
    if(!window)return true;
    std::string next=std::to_string(seq);
    if(!css)return rt.eval_in_window(window,"location.replace('/index.html?r="+next+"')");
    return rt.eval_in_window(window,"(async()=>{await Promise.all([...document.querySelectorAll('link[rel=stylesheet]')].map(l=>new Promise((ok,bad)=>{let t=l.cloneNode();let u=new URL(l.href);u.searchParams.set('r','"+next+"');t.href=u.href;t.onload=()=>{l.remove();ok()};t.onerror=bad;l.after(t)})));requestAnimationFrame(()=>window.__tureen.emit('preview-ready','"+next+"'))})()");
  }
};
int preview(Channel channel,int fd,const std::string &project){
  Preview p; p.channel=std::move(channel);p.project=project;
  std::string s,bytes; if(!p.channel.receive(s,200)||s!=project||!p.channel.receive(s,20)||!p.channel.receive(bytes,16u<<20))return 5;
  auto number=[](const std::string &s){int64_t n=0;auto r=std::from_chars(s.data(),s.data()+s.size(),n);
    return r.ec==std::errc{}&&r.ptr==s.data()+s.size()?n:int64_t(0);};
  if(number(s)<=0||!p.update(bytes,number(s)))return 5;
  p.rt.set_assets([&](std::string_view path)->std::optional<AssetFile>{if(!path.empty()&&path.front()=='/')path.remove_prefix(1);
    auto entry=p.assets->find(path);if(!entry)return {};return AssetFile{p.assets->stored(*entry),{}};});
  p.rt.add_init_script("addEventListener('load',()=>requestAnimationFrame(()=>window.__tureen.emit('preview-ready',new URL(location.href).searchParams.get('r'))));");
  p.rt.add_init_script(R"(addEventListener("DOMContentLoaded", () => {
    let last = "";
    const publish = () => {
      const title = document.title.slice(0, 128);
      if (title !== last) { last = title; window.__tureen.emit("preview-title", title); }
    };
    new MutationObserver(publish).observe(document.head, {childList:true, subtree:true, characterData:true});
    publish();
  });)");
  p.rt.on_event("preview-title",[&](uint64_t w,const json::Value &v){
    if(v.is_string()&&v.text().size()<=512)p.rt.set_window_title(w,v.text());
  });
  // No native module or remote-eval grant is implicit in a preview.
  FD tx{-1},rx{-1};int pipefd[2];if(pipe(pipefd))return 5;rx.n=pipefd[0];tx.n=pipefd[1];
  int64_t acknowledged=0;
  p.rt.on_event("preview-ready",[&](uint64_t,const json::Value &v){
    if(v.is_string()&&v.text()==std::to_string(p.seq)&&acknowledged<p.seq){
      acknowledged=p.seq;if(write(tx.n,&acknowledged,sizeof acknowledged)!=sizeof acknowledged)p.rt.quit(5);}
  });
  p.rt.on_last_window_closed([&]{p.rt.quit(0);});if(p.rt.init()!=TUREEN_OK)return 4;
  WindowOptions w;w.url+="?r="+s;w.title=project;p.window=p.rt.open_window(w).value_or(0);if(!p.window)return 4;
  std::thread reader([&]{
    auto start=std::chrono::steady_clock::now(),active=start;int64_t last=number(s);
    while(trusted("device",project,p.channel.pin)){
      pollfd f{rx.n,POLLIN,0};int64_t ack=0;
      if(poll(&f,1,15000)<=0||read(rx.n,&ack,sizeof ack)!=sizeof ack||ack!=last||!p.channel.send(std::to_string(ack)))break;
      std::string header;
      while(p.channel.receive(header,20)&&header=="ping"){
        auto now=std::chrono::steady_clock::now();
        if(!trusted("device",project,p.channel.pin)||now-start>std::chrono::hours(168)||now-active>std::chrono::hours(12)||!p.channel.send("pong"))break;
      }
      if(header=="revoked"){revoke("device",project,p.channel.pin);break;}
      auto n=number(header);if(n<=last)break;
      struct Update {Preview *p;int64_t n;std::string bytes;};auto u=std::make_unique<Update>(Update{&p,n,{}});
      if(!p.channel.receive(u->bytes,16u<<20))break;
      if(tureen_pal_post_main([](void *v){std::unique_ptr<Update> u(static_cast<Update*>(v));
        if(!u->p->update(u->bytes,u->n))u->p->rt.quit(5);},u.get())!=TUREEN_OK)break;
      u.release();last=n;active=std::chrono::steady_clock::now();
    }
    tureen_pal_post_main([](void *v){static_cast<Preview*>(v)->rt.quit(0);},&p);
  });
  int rc=p.rt.run();shutdown(fd,SHUT_RDWR);close(tx.n);tx.n=-1;reader.join();return rc;
}
}
int device_main(int argc,char **argv){
  signal(SIGPIPE,SIG_IGN);std::string op=argv[1],err;
  if(op=="--forget"&&argc==4)return valid_pin(argv[3])&&confirm("Forget host "+std::string(argv[3]))&&revoke("device",argv[2],argv[3])?0:1;
  auto id=identity("device",err);if(!id){std::cerr<<err<<"\n";return 4;}
  if(op=="--accepted" && argc==3 && valid_app_id(argv[2])){
    const std::string project=argv[2];
    FD fd{STDIN_FILENO}; timeout(fd.n,5);
    auto c=handshake(*id,fd.n,true,[&](auto &pin){return trusted("device",project,pin);});
    if(!c)return 6;
    timeout(fd.n,20);return preview(std::move(*c),fd.n,project);
  }
  if(op=="--pair"&&argc==2){
    char buf[1025];if(!std::cin.getline(buf,sizeof buf))return 2;auto o=parse_offer(buf,time(nullptr));if(!o)return 2;
    if(!confirm("Trust host "+o->pin+" for "+o->project)||time(nullptr)>=o->expires)return 6;
    FD fd{tcp(o->endpoint,false)};auto c=handshake(*id,fd.n,false,[&](auto &pin){return pin==o->pin;});
    if(!c||time(nullptr)>=o->expires)return 6;
    timeout(fd.n,120);std::string ack;
    return c->send(o->secret)&&c->receive(ack,8)&&ack=="paired"&&grant("device",o->project,c->pin)?0:6;
  }
  if(op!="--serve"||argc!=4||!valid_app_id(argv[2])||!valid_endpoint(argv[3]))return 2;
  std::string project=argv[2],ep=argv[3];if(peers("device",project).empty())return 7;
  FD srv{tcp(ep,true)};if(srv.n<0)return 5;
  Advertisement ad(std::stoi(ep.substr(ep.find(':')+1)),ep.rfind("127.",0)!=0);
  std::cout<<"listening "<<ep<<std::endl;
  const auto end=std::chrono::steady_clock::now()+std::chrono::hours(12);
  while(std::chrono::steady_clock::now()<end && !peers("device",project).empty()){
    pollfd wait{srv.n,POLLIN,0};
    if(poll(&wait,1,1000)<=0)continue;
    FD fd{accept4(srv.n,nullptr,nullptr,SOCK_CLOEXEC)};if(fd.n<0)continue;
    // One preview at a time. A fresh process isolates the GTK/WebKit lifecycle
    // on reconnection; the listener and advertisement belong to the supervisor.
    auto parent=getpid();auto child=fork();
    if(child==0){
      prctl(PR_SET_PDEATHSIG,SIGTERM);
      if(getppid()!=parent || dup2(fd.n,STDIN_FILENO)<0)_exit(4);
      execl("/proc/self/exe","tureen-dev-runtime","--accepted",project.c_str(),(char*)nullptr);
      _exit(4);
    }
    if(child<0)return 4;
    close(fd.n);fd.n=-1;
    while(waitpid(child,nullptr,0)<0 && errno==EINTR){}
    usleep(100000);
  }
  return 0;
}
}
