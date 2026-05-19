#include "ntp.h"

#include <Arduino.h>
#include <time.h>
#include <string.h>

namespace ntp {

// POSIX TZ string. Default UTC; M9 polish will move this into NVS so the user
// can pick a timezone from the provisioning portal. To override locally for
// dev, edit this line — e.g. Australia/Melbourne is:
//   "AEST-10AEDT,M10.1.0,M4.1.0/3"
// Australia/Melbourne — AEST (UTC+10) / AEDT (UTC+11). DST starts on the
// first Sunday of October and ends on the first Sunday of April at 3am.
static constexpr const char* TZ_POSIX = "AEST-10AEDT,M10.1.0,M4.1.0/3";

void begin() {
  configTzTime(TZ_POSIX, "pool.ntp.org", "time.google.com");
}

bool now_hhmm(char* out, size_t n) {
  if (!out || n < 6) return false;
  const time_t t = time(nullptr);
  // Pre-2023 timestamps mean the SNTP client hasn't synced yet.
  if (t < 1700000000) {
    strncpy(out, "--:--", n);
    out[n - 1] = '\0';
    return false;
  }
  struct tm tm_now;
  localtime_r(&t, &tm_now);
  snprintf(out, n, "%02d:%02d", tm_now.tm_hour, tm_now.tm_min);
  return true;
}

}  // namespace ntp
