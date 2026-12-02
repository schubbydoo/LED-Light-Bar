// Which board this is, and which bridge it obeys. Plain C++ with no Arduino calls,
// so test/run.sh can check the rules on a PC.
//
// A COPY of the servo board's firmware/jaw/ident.h (Servo-Sensor-board 09d7d01), so
// the light bar follows the same rules (docs/10-light-bar-id.md). Only these differ:
// ID_PREFIX and FIRST_BOARD (the bridge is the same one). If the servo board's rules change, change
// this file to match; `diff` the two to check.
//
// Design: the SFX Box repo's sfx-box-standalone-board-design.md §2a, §8b, §8c, and
// the Servo-Sensor-board repo's docs/10-standalone-review.md §7.
//
// THIS IS NOT SECURITY. A MAC can be faked and the packets are not encrypted. The
// checks stop mistakes: another board's broadcast taking the one-line buffer, or a
// second bridge moving someone else's servos.
#pragma once
#include <stdint.h>
#include <stddef.h>
#include <string.h>

namespace ident {

static const size_t MAX_LINE  = 240;       // bytes: the longest line either way, acks included
static const size_t ALIAS_MAX = 32;        // bytes, before encoding
static const size_t ALIAS_ENC = ALIAS_MAX * 3 + 1;
static const size_t ID_SIZE   = 16;        // "lb" + 12 hex digits + NUL = 15, one spare
static const char   ID_PREFIX[] = "lb";    // the servo board's is "ss"

// The one board that existed before pairing did, and the bridge compiled into it.
// They apply ONLY when this is that board and nothing was ever saved. As a general
// default they would make every new board start out paired and never say hello.
static const uint8_t FIRST_BOARD[6]  = {0xF0, 0x9E, 0x9E, 0xB2, 0xA8, 0x28};   // today's light bar
static const uint8_t FIRST_BRIDGE[6] = {0xF0, 0x9E, 0x9E, 0xB2, 0x3D, 0x38};

// Where a command came from. Some are allowed from only some places.
enum Source { FROM_USB, FROM_RADIO };
struct Origin {
  Source  src;
  uint8_t mac[6];                          // the sender; radio only
};

// Saved as ONE blob, so a power cut leaves the old pairing or the new one and never
// half of each. All bytes: no padding.
struct Pairing {
  uint8_t version;
  uint8_t paired;                          // 0 is saved too: an `unpair` must survive a restart
  uint8_t bridge[6];
  char    id[ID_SIZE];
};
static const uint8_t PAIRING_VERSION = 1;

enum Stored { NEVER_SAVED, UNREADABLE, SAVED };

inline void hexId(const uint8_t* mac, int from, char* out) {
  static const char* H = "0123456789abcdef";
  *out++ = ID_PREFIX[0]; *out++ = ID_PREFIX[1];
  for (int i = from; i < 6; i++) { *out++ = H[mac[i] >> 4]; *out++ = H[mac[i] & 15]; }
  *out = 0;
}
inline void shortId(const uint8_t* mac, char* out) { hexId(mac, 3, out); }   // lbb2a828
inline void fullId(const uint8_t* mac, char* out)  { hexId(mac, 0, out); }   // lbf09e9eb2a828

// The box picks the full form when two boards share a short ID. No other ID is accepted.
inline bool ownId(const uint8_t* mac, const char* id) {
  char s[ID_SIZE];
  shortId(mac, s); if (!strcmp(id, s)) return true;
  fullId(mac, s);  return !strcmp(id, s);
}

// A real device's address: not all zero, not broadcast or multicast.
inline bool unicast(const uint8_t* mac) {
  if (mac[0] & 1) return false;
  for (int i = 0; i < 6; i++) if (mac[i]) return true;
  return false;
}

inline bool usable(const Pairing& p, const uint8_t* own) {
  if (p.version != PAIRING_VERSION || p.paired > 1) return false;
  if (!memchr(p.id, 0, ID_SIZE) || !ownId(own, p.id)) return false;   // e.g. flash copied from another board
  return !p.paired || unicast(p.bridge);
}

// What to start up as. Something saved but unreadable means UNPAIRED, never the
// compiled-in bridge: it may have been an `unpair`.
inline Pairing atBoot(Stored stored, const Pairing& saved, const uint8_t* own) {
  if (stored == SAVED && usable(saved, own)) return saved;
  Pairing p;
  memset(&p, 0, sizeof p);
  p.version = PAIRING_VERSION;
  shortId(own, p.id);
  if (stored == NEVER_SAVED && !memcmp(own, FIRST_BOARD, 6)) {
    p.paired = 1;
    memcpy(p.bridge, FIRST_BRIDGE, 6);
  }
  return p;
}

inline bool isControl(uint8_t c) { return c < 0x20 || c == 0x7F; }

// A received line is taken whole or not at all.
inline bool lineOk(const uint8_t* d, int len) {
  if (len < 1 || (size_t)len > MAX_LINE) return false;
  for (int i = 0; i < len; i++) if (isControl(d[i])) return false;
  return true;
}

inline bool isPairLine(const uint8_t* d, int len) { return len > 5 && !memcmp(d, "pair ", 5); }

// May this sender's line be read at all? Asked BEFORE the line takes the buffer.
inline bool accepts(const Pairing& me, const uint8_t* from, const uint8_t* d, int len) {
  if (me.paired) return !memcmp(from, me.bridge, 6);
  return unicast(from) && isPairLine(d, len);
}

inline bool aliasOk(const char* s) {
  size_t n = strlen(s);
  if (n > ALIAS_MAX) return false;
  for (size_t i = 0; i < n; i++) if (isControl((uint8_t)s[i])) return false;
  return true;
}

// Percent-encode, so an alias can never look like another field or another tag.
// `out` must hold ALIAS_ENC bytes.
inline void encodeAlias(const char* s, char* out) {
  static const char* H = "0123456789ABCDEF";
  for (size_t n = 0; *s && n < ALIAS_MAX; s++, n++) {
    uint8_t c = (uint8_t)*s;
    bool plain = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9')
                 || c == '-' || c == '_' || c == '.' || c == '~';
    if (plain) { *out++ = (char)c; continue; }
    *out++ = '%'; *out++ = H[c >> 4]; *out++ = H[c & 15];
  }
  *out = 0;
}

// How much of a too-long reply to send: at most MAX_LINE bytes, and never half of a
// UTF-8 character.
inline size_t clipLen(const char* s, size_t len) {
  if (len <= MAX_LINE) return len;
  size_t n = MAX_LINE;
  while (n > 0 && ((uint8_t)s[n] & 0xC0) == 0x80) n--;
  return n;
}

}  // namespace ident
