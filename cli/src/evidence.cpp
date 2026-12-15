// Evidence is private local diagnostic data, not a signed attestation.
#include "test_runner.h"
#include "minisign.h"

#include <algorithm>
#include <cerrno>
#include <cctype>
#include <fcntl.h>
#include <filesystem>
#include <ctime>
#include <openssl/evp.h>
#include <sys/stat.h>
#include <unistd.h>

namespace tureen::cli::testing {
std::string redact(std::string s) {
  std::string lower = s;
  std::transform(lower.begin(), lower.end(), lower.begin(), [](unsigned char c) { return std::tolower(c); });
  for (auto marker : {"authorization", "cookie", "bearer ", "password", "secret", "token", "api_key", "api-key",
                      "ghp_", "gho_", "ghu_", "ghs_", "ghr_", "github_pat_", "sk-", "eyj", "akia", "aiza",
                      "xoxb-", "xoxa-", "xoxp-", "xoxr-", "xoxs-", "-----begin "})
    if (lower.find(marker) != std::string::npos) return "[redacted]";
  s.resize(std::min(s.size(), size_t(512)));
  while (!s.empty() && !json::valid_utf8(s)) s.pop_back();
  return s;
}
namespace {
bool ensure_dir(const std::string &p) {
  if (mkdir(p.c_str(), 0700) && errno != EEXIST) return false;
  struct stat st{};
  return lstat(p.c_str(), &st) == 0 && S_ISDIR(st.st_mode) && st.st_uid == geteuid() && !(st.st_mode & 0022);
}
std::string lines(const Value &v) {
  std::string out;
  for (const auto &x : v.items()) out += json::write(x) + "\n";
  return out;
}
const char *const files[] = {"summary.json","environment.json","steps.ndjson","snapshots/before.json",
  "snapshots/after.json","screenshots/failure.png","console.ndjson","ipc.ndjson","permissions.ndjson"};
// Do not recursively unlink user data. Retire only completed, owned
// bundles with a generated name; if Trash is unavailable, leave them.
void expire(const std::string &root) {
  auto gio=which("gio");
  if (!gio) return;
  std::error_code ec;
  size_t moved=0;
  for (std::filesystem::directory_iterator it(root,ec),end; !ec && it!=end && moved<8; it.increment(ec)) {
    const auto &p=it->path();
    if (!valid_id(p.filename().string(),"ev_")) continue;
    struct stat st{};
    if (lstat(p.c_str(),&st) || !S_ISDIR(st.st_mode) || st.st_uid!=geteuid() ||
        std::difftime(std::time(nullptr),st.st_mtime)<30*86400 || !is_file((p/"manifest.json").string())) continue;
    std::string output;
    if (run_capture({*gio,"trash","--",p.string()},output,2000,true)==0) ++moved;
    else break;
  }
}
}  // namespace

std::string str(const Value &v, const char *k) {
  const Value *p = v.get(k);
  return p && p->is_string() ? p->text() : "";
}
std::optional<std::string> bounded_file(const std::string &p, size_t limit) {
  int fd = open(p.c_str(), O_RDONLY|O_NOFOLLOW|O_NONBLOCK|O_CLOEXEC);
  if (fd < 0) return {};
  struct stat st{};
  bool ok = !fstat(fd,&st) && S_ISREG(st.st_mode) && st.st_size >= 0 && static_cast<uint64_t>(st.st_size) <= limit;
  std::string out;
  char buf[8192];
  while (ok) {
    auto n = read(fd, buf, sizeof buf);
    if (!n) break;
    if (n < 0 && errno == EINTR) continue;
    if (n < 0 || static_cast<size_t>(n) > limit-out.size()) {ok=false; break;}
    out.append(buf,static_cast<size_t>(n));
  }
  close(fd);
  return ok ? std::optional<std::string>(std::move(out)) : std::nullopt;
}
bool valid_id(const std::string &id, const std::string &prefix) {
  return id.size() == prefix.size()+24 && id.compare(0,prefix.size(),prefix)==0 &&
    id.find_first_not_of("0123456789abcdef",prefix.size()) == std::string::npos;
}
std::string private_dir(const std::string &project, const char *category) {
  auto root = join_path(project,".tureen"), dir = join_path(root,category);
  if (!ensure_dir(root) || !ensure_dir(dir)) return {};
  struct stat st{};
  return lstat(dir.c_str(),&st) == 0 && !(st.st_mode & 0077) ? dir : "";
}
std::string digest(const std::string &data) {
  unsigned char md[EVP_MAX_MD_SIZE]; unsigned int n=0;
  if (!EVP_Digest(data.data(),data.size(),md,&n,EVP_sha256(),nullptr) || n!=32) return {};
  return minisign::hex({reinterpret_cast<const char *>(md),n});
}

Maybe collect(const SessionInfo &s, const std::string &test, const std::string &reason, int64_t ms, Error &err) {
  auto root = private_dir(s.project,"evidence"), id = "ev_"+random_hex(12), dir = join_path(root,id);
  err = {"E_EVIDENCE","cannot create private evidence bundle","check .tureen/evidence permissions",kFailure};
  if (root.empty() || mkdir(dir.c_str(),0700) || !ensure_dir(dir+"/screenshots") || !ensure_dir(dir+"/snapshots")) return {};
  expire(root);
  Value hashes=Value::object(), missing=Value::array();
  bool written = true;
  auto save = [&](const char *name,const std::string &bytes) {
    auto hash = digest(bytes);
    if (hash.empty() || !write_file(join_path(dir,name),bytes,true)) written = false;
    else hashes.set(name,Value::string(hash));
  };
  Error capture;
  auto diagnostics = eval(s,"__tureen_evidence.diagnostics()",capture);
  Value d = diagnostics.value_or(Value::object());
  auto part = [&](const char *key, const char *name, bool ndjson=false) {
    if (auto p = d.get(key)) save(name, ndjson ? lines(*p) : json::write(*p)+"\n");
    else missing.push(Value::string(name));
  };
  part("environment",files[1]); part("steps",files[2],true); part("before",files[3]); part("after",files[4]);
  auto masked = eval(s,"__tureen_evidence.mask()",capture);
  Maybe png;
  if (masked && masked->as_bool()) png=session_call(s,"ui.screenshot",Value::object(),capture);
  eval(s,"__tureen_evidence.unmask()",capture);
  Value screenshotMeta=Value::object();
  if (png) {
    for (auto k : {"incomplete","surfaces","visualMasks"})
      if (auto v=png->get(k)) screenshotMeta.set(k,*v);
  }
  auto bytes = png ? minisign::base64_decode(str(*png,"base64")) : std::nullopt;
  if (bytes && bytes->compare(0,8,"\x89PNG\r\n\x1a\n",8)==0) save(files[5],*bytes);
  else missing.push(Value::string(files[5]));
  Value query=Value::object();
  query.set("since",Value::number(1)); query.set("limit",Value::number(2000));
  auto logs=session_call(s,"logs.query",query,capture);
  if (logs && logs->get("entries")) {
    Value entries = Value::array();
    for (const auto &raw:logs->get("entries")->items()) {
      Value row=Value::object();
      row.set("level",Value::string(redact(str(raw,"level"))));
      row.set("ts",Value::string(str(raw,"ts")));
      row.set("message",Value::string(redact(str(raw,"message"))));
      auto source=str(raw,"source");
      row.set("source",Value::string(redact(source.substr(0,source.find('?')))));
      entries.push(std::move(row));
    }
    save(files[6],lines(entries));
  } else missing.push(Value::string(files[6]));
  part("ipc",files[7],true);
  if (auto ipc=d.get("ipc")) {
    Value perms=Value::array();
    for(const auto &x:ipc->items()) if(str(x,"error")=="E_PERMISSION_DENIED") perms.push(x);
    save(files[8],lines(perms));
  } else missing.push(Value::string(files[8]));
  Value summary=Value::object();
  summary.set("id",Value::string(id)); summary.set("test",Value::string(redact(test)));
  summary.set("verdict",Value::string(reason.empty()?"collected":"failed"));
  summary.set("error",Value::string(redact(reason)));
  summary.set("runtime",d.get("environment") ? Value::string(str(*d.get("environment"),"runtime")) : Value());
  if (logs && logs->get("dropped")) summary.set("droppedLogs",*logs->get("dropped"));
  summary.set("device",Value::string("local")); summary.set("durationMs",Value::number(ms));
  summary.set("inputMethod",Value::string("DOM (untrusted events)"));
  summary.set("missing",std::move(missing));
  if (auto v=screenshotMeta.get("incomplete")) summary.set("screenshotIncomplete",*v);
  if (auto v=screenshotMeta.get("surfaces")) summary.set("surfaces",*v);
  if (auto v=screenshotMeta.get("visualMasks")) summary.set("visualMasks",*v);
  for(auto k:{"locator","nearest"}) if(auto v=d.get(k)) summary.set(k,*v);
  summary.set("next",Value::string("Compare the failing locator in steps.ndjson with snapshots/after.json; check IPC denials and console errors."));
  save(files[0],json::write(summary)+"\n");
  Value manifest=Value::object();
  manifest.set("version",Value::number(1)); manifest.set("sha256",std::move(hashes));
  if (!written || !write_file(dir+"/manifest.json",json::write(manifest)+"\n",true)) return {};
  summary.set("path",Value::string(".tureen/evidence/"+id));
  return summary;
}

Maybe evidence_get(const std::string &project,const std::string &id,Error &err) {
  err={"E_VERIFICATION","invalid or incomplete evidence bundle","use the ev_ id from the test result",kVerification};
  if (!valid_id(id,"ev_")) return {};
  auto root=private_dir(project,"evidence"), dir=join_path(root,id);
  auto real=real_path(dir);
  if (root.empty() || !real || *real!=dir) return {};
  auto raw=bounded_file(dir+"/manifest.json",65536);
  if (!raw) return {};
  auto manifest=json::parse(*raw);
  auto hashes=manifest.value.get("sha256");
  if (!manifest.ok() || !manifest.value.get("version") || manifest.value.get("version")->as_int()!=1 ||
      !hashes || !hashes->get(files[0])) return {};
  Maybe summary;
  for(const auto &f:hashes->fields()) {
    if (std::find(std::begin(files),std::end(files),f.first)==std::end(files)) return {};
    auto path=dir+"/"+f.first;
    if (real_path(path)!=std::optional<std::string>(path)) return {};
    auto data=bounded_file(path,32u<<20);
    if (!data || !f.second.is_string() || digest(*data)!=f.second.text()) return {};
    if(f.first==files[0]) {
      auto p=json::parse(*data);
      if (!p.ok() || str(p.value,"id")!=id) return {};
      summary=p.value;
    }
  }
  if (!summary || !summary->get("missing") || !summary->get("missing")->is_array()) return {};
  const auto &missing=summary->get("missing")->items();
  for (auto file:files) {
    bool absent=std::any_of(missing.begin(),missing.end(),[&](const auto &name){return name.is_string() && name.text()==file;});
    if (absent == (hashes->get(file)!=nullptr)) return {};
  }
  summary->set("manifest",manifest.value);
  return summary;
}
}  // namespace tureen::cli::testing
