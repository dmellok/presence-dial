#pragma once

#include <stddef.h>

// Wall-clock time via SNTP, used for the launcher clock and message
// timestamps from M5 onwards.

namespace ntp {

  void begin();

  // Fills `out` with the current local time as "HH:MM". Returns true if the
  // clock has actually synced; on a fresh boot before sync, fills "--:--"
  // and returns false. `out` must be at least 6 bytes.
  bool now_hhmm(char* out, size_t n);

}  // namespace ntp
