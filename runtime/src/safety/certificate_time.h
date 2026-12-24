#pragma once

#include <ctime>
#include <openssl/x509.h>

namespace tureen::safety {

// Use one clock sample for both comparisons. ASN1_TIME_cmp_time_t returns
// -2 on malformed input: unlike a date before now, that must never pass.
inline bool certificate_current(const X509 *leaf, std::time_t now = std::time(nullptr)) {
  if (!leaf || now == static_cast<std::time_t>(-1)) return false;
  const auto *start = X509_get0_notBefore(leaf);
  const auto *end = X509_get0_notAfter(leaf);
  if (!start || !end) return false;
  const int before = ASN1_TIME_cmp_time_t(start, now);
  return (before == -1 || before == 0) && ASN1_TIME_cmp_time_t(end, now) == 1;
}

}  // namespace tureen::safety
