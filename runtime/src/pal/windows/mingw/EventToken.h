// MinGW-w64 shim: WebView2.h includes the Windows SDK header "EventToken.h",
// which mingw-w64 ships in lower case or not at all. Used only by MinGW builds.
#pragma once
#if __has_include(<eventtoken.h>)
#include <eventtoken.h>
#else
#include <stdint.h>
typedef struct EventRegistrationToken {
  int64_t value;
} EventRegistrationToken;
#endif
