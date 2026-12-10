// Built as a separate JNI library packaged only in the dev flavor. Reuse the
// Linux wire parsers; no Java copy of the offer grammar or pack format.
#include <jni.h>
#include "protocol.h"
#include "pack.h"

namespace {
std::string bytes(JNIEnv *env, jbyteArray data) {
  std::string result(env->GetArrayLength(data), '\0');
  env->GetByteArrayRegion(data, 0, result.size(), reinterpret_cast<jbyte *>(result.data()));
  return result;
}
}
#define WIRE(type, name) extern "C" JNIEXPORT type JNICALL Java_dev_tureen_host_Wire_##name

WIRE(jobjectArray, parseOffer)(JNIEnv *env, jclass, jbyteArray input, jlong now) {
  if (!input || env->GetArrayLength(input) > 1024) return nullptr;
  auto o = tureen::pairing::parse_offer(bytes(env, input), now);
  if (!o) return nullptr;
  auto out = env->NewObjectArray(5, env->FindClass("java/lang/String"), nullptr);
  if (!out) return nullptr;
  int i = 0;
  for (auto &s : {o->project, o->pin, o->endpoint, o->secret, std::to_string(o->expires)}) {
    auto value = env->NewStringUTF(s.c_str()); // offer fields are validated ASCII
    if (!value) return nullptr;
    env->SetObjectArrayElement(out, i++, value);
  }
  return out;
}

WIRE(jboolean, endpoint)(JNIEnv *env, jclass, jbyteArray input) {
  return input && env->GetArrayLength(input) <= 21 && tureen::pairing::valid_endpoint(bytes(env, input));
}

WIRE(jboolean, index)(JNIEnv *env, jclass, jbyteArray input, jbyteArray project, jobject snapshot) {
  if (!input || env->GetArrayLength(input) > (16 << 20) || !project || env->GetArrayLength(project) > 200)
    return false;
  auto buf = bytes(env, input);
  std::string error;
  auto p = tureen::pack::parse(buf, error);
  if (!p || p->manifest != bytes(env, project) || !p->find("index.html") || p->entries.size() > 4096) return false;
  auto put = env->GetMethodID(env->GetObjectClass(snapshot), "entry", "([BII)Z");
  if (!put) return false;
  size_t total = 0;
  for (const auto &e : p->entries) {
    if (e.encoding != tureen::pack::Encoding::Stored || e.size > (16u << 20) - total) return false;
    total += e.size;
    auto path = env->NewByteArray(e.path.size());
    if (!path) return false;
    env->SetByteArrayRegion(path, 0, e.path.size(), reinterpret_cast<const jbyte *>(e.path.data()));
    auto ok = env->CallBooleanMethod(snapshot, put, path,
        static_cast<jint>(p->data.data() - buf.data() + e.offset), static_cast<jint>(e.size));
    env->DeleteLocalRef(path);
    if (env->ExceptionCheck() || !ok) return false;
  }
  return true;
}
