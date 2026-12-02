/*
  Which received packets the bar takes. Plain C++ with no Arduino or radio
  code, so test/run.sh checks the same file the sketch compiles.
*/
#pragma once

#include <stdint.h>
#include <string.h>
#include "ident.h"

namespace barlink {

// The longest line in either direction, matching the bridge's MAX_LINE.
constexpr int MAX_LINE = (int)ident::MAX_LINE;

enum RxVerdict {
  RX_TAKE = 0,
  RX_NOT_BRIDGE,      // not from our bridge; or, unpaired, anything but `pair <id>`
  RX_BAD_LENGTH,      // empty, longer than MAX_LINE, or holding a control character:
                      // refused whole, never cut short
  RX_BUSY             // loop() has not taken the previous line yet
};

// Checked BEFORE the one-line buffer is touched, in the servo board's order: the
// line, then the sender, then the buffer. The bar holds one line, so a stranger's
// packet must be refused before it can use that buffer and cost us a cue or a
// track chunk. This prevents mix-ups; it is not security, because a MAC can be faked.
//
// `unpairing`: an `unpair` has been saved and its reply is still going out. Nothing
// more comes in.
inline RxVerdict judge(const ident::Pairing& me, bool unpairing, const uint8_t* src,
                       const uint8_t* data, int len, bool pending) {
  if (!data || !ident::lineOk(data, len))                            return RX_BAD_LENGTH;
  if (!src || unpairing || !ident::accepts(me, src, data, len))      return RX_NOT_BRIDGE;
  if (pending)                                                       return RX_BUSY;
  return RX_TAKE;
}

}  // namespace barlink
