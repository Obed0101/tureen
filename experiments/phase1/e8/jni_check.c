/* Checks the JNI function-table indices the Zig core uses against jni.h.
 * Compiled (syntax only) with the NDK and with the desktop JDK headers. */
#include <stddef.h>
#include <jni.h>
#ifdef __ANDROID__
#define TABLE struct JNINativeInterface
#else
#define TABLE struct JNINativeInterface_
#endif
#define CHECK(name, index) \
  _Static_assert(offsetof(TABLE, name) == (index) * sizeof(void *), #name);
CHECK(NewStringUTF, 167)
CHECK(GetStringUTFLength, 168)
CHECK(GetStringUTFChars, 169)
CHECK(ReleaseStringUTFChars, 170)
CHECK(NewByteArray, 176)
CHECK(SetByteArrayRegion, 208)
