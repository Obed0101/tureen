// Drives an isolated, static dev session; trusted test code runs inside the
// WebView, not in a host shell. Each case gets fresh app data and page state.
#include "test_runner.h"
#include "commands.h"
#include "manifest.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <string_view>
#include <array>
#include <fcntl.h>
#include <sys/stat.h>
#include <thread>
#include <unistd.h>

namespace tureen::cli::testing {
namespace fs = std::filesystem;
using Clock = std::chrono::steady_clock;
Maybe eval(const SessionInfo &s, const std::string &js, Error &err) {
  Value args = Value::object();
  args.set("js", Value::string(js));
  args.set("window", Value::string("main"));
  auto out = session_call(s,"dev.eval",args,err,12000);
  if (out && out->get("result")) return *out->get("result");
  return {};
}
namespace {
const char *help = "tureen test [--project DIR] [--file NAME.test.js] [--name NAME] [--list] [--json]\n"
  "tureen record [--project DIR] [--file NAME.test.js] [--name NAME] [--json]\n"
  "tureen replay rec_ID [--project DIR] [--live | --export] [--json]\n"
  "tureen evidence collect [--session ID] | get ev_ID [--project DIR] [--json]\n";

struct Session {
  std::optional<SessionInfo> info;
  std::string profile;
  int lifetime = -1;
  ~Session() {
    if (lifetime >= 0) close(lifetime);
    if (info) {
      const auto deadline=Clock::now()+std::chrono::seconds(6);
      struct stat st{};
      while (lstat(info->socket.c_str(),&st)==0) {
        if (Clock::now()>=deadline) return;  // Never clean up a live runtime's profile.
        std::this_thread::sleep_for(std::chrono::milliseconds(25));
      }
    }
    std::error_code ignored_ec;
    if (!profile.empty()) fs::remove_all(profile,ignored_ec);
  }
  bool start(const std::string &project, const std::string &mode, Error &err) {
    auto runtime = find_dev_runtime(&project);
    if (!runtime) {err={"E_RUNTIME_MISSING","no dev runtime found","set TUREEN_DEV_RUNTIME",kEnvironment};return false;}
    // The session registry and temp dir also belong to this case. Keep
    // display authentication, not the user's real app data or preferences.
    std::string pattern="/tmp/tureen-test-XXXXXX";
    if (!mkdtemp(pattern.data())) {err={"E_IO","cannot create private test profile","",kEnvironment};return false;}
    const std::string dir=profile=pattern;
    std::vector<std::string> argv={"/usr/bin/env","HOME="+dir,"XDG_CONFIG_HOME="+dir+"/config",
        "XDG_DATA_HOME="+dir+"/data","XDG_CACHE_HOME="+dir+"/cache","TUREEN_TEST_MODE="+mode,
        "XDG_RUNTIME_DIR="+dir,"TMPDIR="+dir,"TUREEN_DEV_URL=","TUREEN_DEV_RUNTIME="+*runtime};
    if (const char *home = std::getenv("HOME"); home && !std::getenv("XAUTHORITY"))
      argv.push_back("XAUTHORITY="+std::string(home)+"/.Xauthority");
    auto exe=self_exe();
    if(exe.empty()) exe=which("tureen").value_or("");
    if(exe.empty()) {err={"E_ENVIRONMENT","cannot locate the CLI executable","",kEnvironment};return false;}
    // EOF also supervises SIGKILL: a detached session cannot outlive
    // its test runner just because C++ destructors did not run.
    std::array<int, 2> fd{};
    if (pipe(fd.data()) < 0) {
      err={"E_IO","cannot supervise test session","",kEnvironment};
      return false;
    }
    lifetime = fd[1];
    if (fcntl(lifetime,F_SETFD,FD_CLOEXEC) < 0) {
      close(fd[0]);
      err={"E_IO","cannot isolate test session descriptor","",kEnvironment};
      return false;
    }
    argv.push_back("TUREEN_TEST_LIFETIME_FD=" + std::to_string(fd[0]));
    argv.insert(argv.end(),{exe,"dev","--detach","--no-vite","--json","--project",project});
    std::string stdout_text;
    int code=run_capture(argv,stdout_text,95000);
    close(fd[0]);
    auto reply=json::parse(stdout_text);
    if (code || !reply.ok() || str(reply.value,"session").empty()) {
      const auto *e=reply.value.get("error");
      err={"E_SESSION_START",e?str(*e,"message"):"dev runtime did not start","check the display and dev runtime",kEnvironment};
      return false;
    }
    info.emplace();
    info->id=str(reply.value,"session"); info->project=project;
    info->socket=join_path(dir,"tureen/"+info->id+".sock");
    const auto deadline=Clock::now()+std::chrono::seconds(20);
    while (Clock::now()<deadline) {
      auto v=session_call(*info,"session.info",Value::object(),err,1000);
      if (!v) return false;
      if (auto w=v->get("windows")) for (const auto &label:w->items()) if(label.text()=="main") return true;
      std::this_thread::sleep_for(std::chrono::milliseconds(25));
    }
    err={"E_TIMEOUT","the main window did not load","tests require a main window",kEnvironment};
    return false;
  }
};
int output(const Value &v, int status) {
  std::puts(json::write(v).c_str()); return status;
}
bool suite_file(const std::string &s) {
  return s.size()>8 && s.size()<160 && s.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-_.")==std::string::npos &&
    (s.substr(s.size()-8)==".test.js" || s.substr(s.size()-8)==".test.ts");
}
// The fixture API runs in the same CSP-constrained realm as the app. Bind
// the documented import locally instead of granting eval to page scripts.
std::optional<std::string> registration(const std::string &path, Error &err) {
  err={"E_CONFIG","cannot load test source","check its size, type and permissions",kConfig};
  auto source=bounded_file(path,128u<<10);
  if (!source) return {};
  if (fs::path(path).extension()==".js") {
    // A plain JS fixture with the standard import needs no host toolchain.
    std::string_view rest(*source);
    auto take=[&](std::string_view word) {
      rest.remove_prefix(std::min(rest.size(),rest.find_first_not_of(" \r\t\n")));
      if (rest.substr(0,word.size())!=word) return false;
      rest.remove_prefix(word.size()); return true;
    };
    if (take("import") && take("{") && take("test") && take(",") && take("expect") &&
        take("}") && take("from") && (take("\"@tureen/test\"") || take("'@tureen/test'"))) {
      take(";");
      return "(()=>{const {test,expect}=__tureen_test;\n"+std::string(rest)+
             "\nreturn __tureen_test.names()})()";
    }
  }
  // Compile a private copy, without loading a project's tsconfig or
  // resolving imports from arbitrary directories. Only the test API can
  // be required by the resulting module in the WebView.
  auto compiler=which("tsc");
  err={"E_TOOLCHAIN","this test needs tsc with --noCheck support on PATH",
       "plain .test.js fixtures with the standard test/expect import need no compiler",kEnvironment};
  if (!compiler) return {};
  std::string pattern="/tmp/tureen-fixture-XXXXXX";
  if (!mkdtemp(pattern.data())) return {};
  fs::path tmp(pattern);
  auto input=(tmp/("fixture"+fs::path(path).extension().string())).string();
  std::string output;
  bool ok=write_file(input,*source,true) && run_capture({*compiler,"--noCheck","--noResolve","--allowJs",
    "--module","commonjs","--target","ES2020","--outDir",(tmp/"out").string(),input},output,20000,true,tmp.string())==0;
  auto js=ok?bounded_file((tmp/"out/fixture.js").string(),256u<<10):std::nullopt;
  std::error_code ec;
  fs::remove_all(tmp,ec);
  if (!js) {err={"E_CONFIG","test did not compile","check its TypeScript syntax and compiler version",kConfig};return {};}
  return "(()=>{const exports={};const require=id=>{if(id==='@tureen/test')return __tureen_test;"
         "throw Error('unsupported test import: '+id)};\n"+*js+"\nreturn __tureen_test.names()})()";
}
Maybe configure(const SessionInfo &s,const std::string &mode,const Value &tape,Error &err) {
  return eval(s,"(__tureen_test.configure("+json::write(Value::string(mode))+",JSON.parse("+
      json::write(Value::string(json::write(tape)))+")),true)",err);
}
Maybe execute_case(const SessionInfo &s,const std::string &call,Error &err) {
  if (!eval(s,"__tureen_test.launch(() => "+call+")",err)) return {};
  auto deadline=Clock::now()+std::chrono::seconds(60);
  while (Clock::now()<deadline) {
    auto state=eval(s,"__tureen_test.status()",err);
    if (!state) return {};
    if (auto done=state->get("done"); done && done->as_bool()) {
      if (auto v=state->get("value")) return *v;
      err={"E_TEST",str(*state,"error"),"",kTests}; return {};
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(25));
  }
  err={"E_TIMEOUT","test did not finish within 60 seconds","",kTests}; return {};
}
}  // namespace

int main(const std::string &cmd,const std::vector<std::string> &argv) {
  Error err;
  std::string problem;
  auto a=parse_args(argv,{"--help","--json","--live","--list","--export"},{"--project","--session","--file","--name"},problem);
  bool json_out=std::find(argv.begin(),argv.end(),"--json")!=argv.end();
  auto usage=[&](std::string why) {return report({"E_USAGE",why,help,kUsage},json_out);};
  if (!a) return usage(problem);
  if (a->has("--help")) {std::fputs(help,stdout);return 0;}
  if (((a->has("--live") || a->has("--export")) && cmd!="replay") || (a->has("--export") && a->has("--live")) ||
      (a->has("--list") && cmd!="test") ||
      (a->has("--session") && cmd!="evidence") || ((cmd=="evidence" || cmd=="replay") &&
      (a->has("--file") || a->has("--name")))) return usage("option does not apply to this command");
  auto project=project_from(*a,err);
  if (cmd=="evidence" && a->positional==std::vector<std::string>{"collect"}) {
    auto s=pick_session(*a,err);
    if (!s) return report(err,json_out);
    auto summary=collect(*s,"session","",0,err);
    if (!summary) return report(err,json_out);
    print_ok(*summary); return 0;
  }
  if (!project) return report(err,json_out);
  if (cmd=="evidence") {
    if (a->positional.size()!=2 || a->positional[0]!="get") return usage("expected collect or get ev_ID");
    auto summary=evidence_get(*project,a->positional[1],err);
    if (!summary) return report(err,json_out);
    print_ok(*summary);return 0;
  }
  auto config=bounded_file(join_path(*project,"tureen.json"),1u<<20);
  auto manifest=config ? parse_manifest(*config,problem) : std::nullopt;
  if (!manifest || !manifest->frontend.dev_url.empty() || manifest->windows.size()>1 ||
      (!manifest->windows.empty() && manifest->windows[0].label!="main"))
    return report({"E_CONFIG","tests require a static frontend and one main window",problem,kConfig},json_out);

  Value tape;
  if (cmd=="replay") {
    if (a->positional.size()!=1 || !valid_id(a->positional[0],"rec_")) return usage("expected recording ID");
    auto root=private_dir(*project,"recordings");
    auto raw=root.empty()?std::nullopt:bounded_file(root+"/"+a->positional[0]+".json",512u<<10);
    auto p=raw?json::parse(*raw):json::ParseResult{};
    if (!p.ok() || !valid_tape(p.value)) return report({"E_RECORDING","invalid or missing recording","",kConfig},json_out);
    tape=std::move(p.value);
    if(a->has("--export")) {
      auto source=export_test(tape);
      if(json_out) {Value v=Value::object();v.set("source",Value::string(source));print_ok(v);}
      else std::fputs(source.c_str(),stdout);
      return 0;
    }
  } else if (!a->positional.empty()) return usage("unexpected positional argument");

  const bool interactive=cmd=="record" && !a->has("--file");
  if (interactive && a->has("--name")) return usage("--name requires --file for record");
  std::vector<std::string> files;
  fs::path tests=fs::path(*project)/"tests";
  if (cmd=="replay" || interactive) files.emplace_back();
  else {
    if (real_path(tests.string())!=std::optional<std::string>(tests.string()))
      return report({"E_CONFIG","missing or linked tests directory","use tests/*.test.js",kConfig},json_out);
    if (auto file=a->get("--file")) {
      if (!suite_file(*file)) return usage("--file must be a test file name inside tests/");
      files.push_back(*file);
    } else {
      std::error_code ec;
      for(fs::directory_iterator it(tests,ec),end;!ec && it!=end;it.increment(ec)) {
        auto name=it->path().filename().string();
        if(suite_file(name)) files.push_back(name);
        if(files.size()>128) return usage("test file limit exceeded");
      }
      if(ec) return report({"E_IO","cannot list tests","",kConfig},json_out);
      std::sort(files.begin(),files.end());
    }
  }
  Value results=Value::array();
  int failed=0;
  for(const auto &file:files) {
    auto source=file.empty()?std::optional<std::string>(""):registration((tests/file).string(),err);
    if (!source) return report(err,json_out);
    std::vector<size_t> selected{0};
    std::string registered;
    for(size_t run=0;run<selected.size();run++) {
      Session owner;
      auto mode=cmd=="replay"?(a->has("--live")?"live":"hermetic"):cmd=="record"?"record":"test";
      auto start=Clock::now();
      if (!owner.start(*project,mode,err)) return report(err,json_out);
      auto &s=*owner.info;
      std::string name=file.empty()?cmd:file;
      bool ok=true;
      if (!file.empty()) {
        auto names=eval(s,*source,err);
        if (!names || !names->is_array() || names->items().empty() || names->items().size()>128 ||
            (run && json::write(*names)!=registered)) {
          ok=false;
          if(names) err={"E_CONFIG","file does not register a stable nonempty test list","",kConfig};
        } else {
          if(a->has("--list")) {
            for (const auto &n:names->items()) {
              if(a->has("--name") && n.text()!=*a->get("--name")) continue;
              Value row=Value::object();row.set("file",Value::string(file));row.set("test",n);results.push(std::move(row));
            }
            break;
          }
          if(!run) {
            registered=json::write(*names);
            selected.clear();
            for(size_t index=0;index<names->items().size();index++)
              if(!a->has("--name") || names->items()[index].text()==*a->get("--name")) selected.push_back(index);
            if(selected.empty()) break;
            if(cmd=="record" && selected.size()>1) return usage("select one test with --name");
          }
          name=names->items()[selected[run]].text();
        }
      }
      if(ok) ok=configure(s,mode,tape,err).has_value();
      Value row=Value::object();
      row.set("file",Value::string(file));row.set("test",Value::string(name));
      if(ok && interactive) {
        std::cerr<<"Recording main. Press Enter to finish.\n";
        std::string line; if(!std::getline(std::cin,line)) {ok=false;err.message="recording interrupted";}
      } else if(ok && cmd=="replay") {
        auto v=execute_case(s,"__tureen_test.replay()",err);
        ok=v && v->get("final") && v->get("final")->is_array() && v->get("calls") && v->get("calls")->as_int() &&
           v->get("inputs") && v->get("inputs")->as_int();
        if(v && !ok) err.message="invalid replay result";
        if(ok) {
          row.set("stateSha256",Value::string(digest(json::write(*v->get("final")))));
          row.set("calls",*v->get("calls"));row.set("inputs",*v->get("inputs"));
        }
      } else if(ok) ok=execute_case(s,"__tureen_test.run("+std::to_string(selected[run])+")",err).has_value();
      if(ok && cmd=="record") {
        auto rec=eval(s,"__tureen_test.recorded()",err);
        ok=false;
        if(rec) {
          auto dir=private_dir(*project,"recordings"),id="rec_"+random_hex(12),bytes=json::write(*rec);
          if(valid_tape(*rec) && !dir.empty() && bytes.size()<=(512u<<10) && write_file(dir+"/"+id+".json",bytes,true)) {
            row.set("recording",Value::string(id)); ok=true;
          } else err.message="recording invalid, too large or not writable";
        }
      }
      row.set("ok",Value::boolean(ok));
      if(!ok) {
        failed++;
        auto why=err.message.empty()?"test failed":err.message;
        auto ev=collect(s,name,why,std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now()-start).count(),err);
        row.set("error",Value::string(redact(why)));
        if(ev) row.set("evidence",*ev->get("path"));
        else row.set("evidenceError",Value::string(err.message));
      }
      results.push(std::move(row));
    }
  }
  if(results.items().empty()) return report({"E_NOT_FOUND","no matching tests","",kConfig},json_out);
  Value out=Value::object();out.set("ok",Value::boolean(!failed));out.set("failed",Value::number(failed));
  out.set("tests",std::move(results));return output(out,failed?kTests:0);
}
}  // namespace tureen::cli::testing
