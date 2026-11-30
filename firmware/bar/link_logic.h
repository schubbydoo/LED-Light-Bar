/*
  Which received packets the bar takes. Plain C++ with no Arduino or radio
  code, so test/run.sh checks the same file the sketch compiles.
*/
#pragma once

#include <stdint.h>
#include <string.h>

namespace barlink {

// The longest line in either direction, matching the bridge's MAX_LINE.
constexpr int MAX_LINE = 240;

enum RxVerdict {
  RX_TAKE = 0,
  RX_NOT_BRIDGE,      // sent by something other than our bridge
  RX_BAD_LENGTH,      // empty, or longer than MAX_LINE: refused, never cut short
  RX_BUSY             // loop() has not taken the previous line yet
};

// The sender is checked FIRST. The bar holds one line, so a stranger's packet
// must be refused before it can use that buffer and cost us a cue or a track
// chunk. This prevents mix-ups; it is not security, because a MAC can be faked.
inline RxVerdict judge(const uint8_t* src, const uint8_t* bridge, int len, bool pending) {
  if (!src || memcmp(src, bridge, 6) != 0) return RX_NOT_BRIDGE;
  if (len <= 0 || len > MAX_LINE)          return RX_BAD_LENGTH;
  if (pending)                             return RX_BUSY;
  return RX_TAKE;
}

}  // namespace barlink
