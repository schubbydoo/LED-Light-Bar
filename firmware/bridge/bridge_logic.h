/*
  Bridge logic that needs no hardware: which prop a line is for, and the queue
  that decides when each line may go out.

  WHY THIS IS A SEPARATE FILE
  There is no way to run an ESP32 in the place this was written, but plain C++
  runs anywhere. Keeping the decisions here — routing, ordering, pacing — means
  they are tested by `test/run.sh` before a board is ever flashed, and the
  sketch is left holding only the parts that genuinely need the radio. The
  Arduino build compiles this file as-is; the test compiles the very same file.

  Nothing in here may include Arduino.h or touch a pin, the radio or a clock.
  Time is always passed in.
*/
#pragma once

#include <stdint.h>
#include <string.h>

namespace bridge {

// Longest payload that goes over the air. ESP_NOW_MAX_DATA_LEN is 250; a track
// chunk is "trk d NN " + 200 base64 characters = ~210, so 240 has headroom.
constexpr int MAX_LINE    = 240;
constexpr int MAX_PEERS   = 16;    // including the bar. ESP-NOW allows 20
constexpr int NAME_SIZE   = 16;    // 15 characters ("ss" + a full MAC is 14) + NUL
constexpr int RX_MAX      = 250;   // a longer received packet is refused, never cut short

// One prop may hold at most QUEUE_PER_PEER of the slots, so a busy prop (or one
// that is switched off) cannot fill the queue and block the others.
constexpr int QUEUE_SLOTS    = 24;
constexpr int QUEUE_PER_PEER = 16;

inline bool isControl(char c) { return (uint8_t)c < 0x20 || (uint8_t)c == 0x7F; }
inline bool isBlank(char c)   { return c == ' ' || c == '\t'; }

// ---------------------------------------------------------------------------
// One line of output, built whole so it can go out in ONE write. A line printed
// in pieces can be lost in the middle when the host falls behind.

struct Line {
  char buf[420];
  int  n;
  Line() : n(0) {}
  Line& c(char ch) { if (n < (int)sizeof(buf) - 2) buf[n++] = ch; return *this; }  // room for \r\n
  Line& s(const char* t) { while (*t) c(*t++); return *this; }
  Line& u(uint32_t v) {
    char d[10]; int k = 0;
    do { d[k++] = (char)('0' + v % 10); v /= 10; } while (v);
    while (k) c(d[--k]);
    return *this;
  }
  Line& mac(const uint8_t* m) {
    static const char* H = "0123456789ABCDEF";
    for (int i = 0; i < 6; i++) { if (i) c(':'); c(H[m[i] >> 4]); c(H[m[i] & 15]); }
    return *this;
  }
  // Text that came over the air. A newline in it could fake a second line from
  // another prop, so control characters are replaced.
  Line& clean(const char* t, int len) {
    for (int i = 0; i < len; i++) c(isControl(t[i]) ? '?' : t[i]);
    return *this;
  }
};

// ---------------------------------------------------------------------------
// Routing.   "@jaw cue 12 0 40"  ->  peer jaw, payload "cue 12 0 40"
//            "cue 12 0 40"       ->  peer 0 (the bar), payload unchanged
//
// A line with no prefix goes to peer 0, and its payload is the line untouched.
// That is the compatibility rule: everything that worked before this existed —
// the box, send.sh, a person typing at a terminal — addresses the bar by saying
// nothing, and must keep working byte for byte.

enum RouteResult { ROUTE_OK = 0, ROUTE_UNKNOWN_PEER = 1, ROUTE_EMPTY = 2 };

inline bool sameName(const char* a, int aLen, const char* b) {
  if ((int)strlen(b) != aLen) return false;
  for (int i = 0; i < aLen; i++) {
    char x = a[i], y = b[i];
    if (x >= 'A' && x <= 'Z') x += 32;
    if (y >= 'A' && y <= 'Z') y += 32;
    if (x != y) return false;
  }
  return true;
}

// `names[0]` is the default peer. On ROUTE_UNKNOWN_PEER, `unknownName` points at
// the name that failed (not terminated — use `unknownLen`).
inline RouteResult route(const char* line, const char* const* names, int nNames,
                         int& peer, const char*& payload,
                         const char*& unknownName, int& unknownLen) {
  peer = 0;
  payload = line;
  unknownName = nullptr;
  unknownLen = 0;
  if (line[0] != '@') return ROUTE_OK;

  const char* name = line + 1;
  int n = 0;
  while (name[n] && name[n] != ' ' && name[n] != '\t') n++;

  int found = -1;
  for (int i = 0; i < nNames && n > 0; i++) {
    if (!names[i] || !names[i][0]) continue;          // a free entry
    if (sameName(name, n, names[i])) { found = i; break; }
  }
  if (found < 0) {
    unknownName = name;
    unknownLen = n;
    return ROUTE_UNKNOWN_PEER;
  }

  const char* rest = name + n;
  while (*rest == ' ' || *rest == '\t') rest++;
  if (!*rest) return ROUTE_EMPTY;        // "@jaw" and nothing to say to it

  peer = found;
  payload = rest;
  return ROUTE_OK;
}

// Strip leading and trailing whitespace in place.
inline void trim(char* s) {
  int n = (int)strlen(s);
  while (n > 0 && (s[n-1] == ' ' || s[n-1] == '\t' || s[n-1] == '\r' || s[n-1] == '\n')) s[--n] = 0;
  int lead = 0;
  while (s[lead] == ' ' || s[lead] == '\t') lead++;
  if (lead) memmove(s, s + lead, strlen(s + lead) + 1);
}

// May this line from the host be acted on? `raw` is the line as typed, before
// trim(), and `len` its real length: a zero byte would otherwise end the line
// early and half of it would be sent. Blanks at either end, and between @name
// and the text, are fine. Any other control character is refused, because a
// servo board ignores a line that has one while the radio still reports "ok".
inline bool hostLineOk(const char* raw, int len) {
  int a = 0, b = len;
  while (a < b && isBlank(raw[a])) a++;
  while (b > a && isBlank(raw[b - 1])) b--;
  if (a < b && raw[a] == '@') {
    while (a < b && !isBlank(raw[a])) { if (isControl(raw[a])) return false; a++; }
    while (a < b && isBlank(raw[a])) a++;
  }
  for (; a < b; a++) if (isControl(raw[a])) return false;
  return true;
}

// ---------------------------------------------------------------------------
// The peer table.
//
// ENTRIES NEVER MOVE. A queued line remembers its prop by position, so moving
// one up would send a line to the wrong prop, and there it could move a servo.
// A dropped entry is left empty and may be reused once its lines are deleted.
//
// Entry 0 is the bar, always. One entry per MAC: adding a MAC that is already
// listed renames its entry.

struct Peer {
  char    name[NAME_SIZE];       // "" = free
  uint8_t mac[6];
};

// The first servo board. Its MAC is the only one that may be called `jaw`.
static const uint8_t YETI_MAC[6] = {0x44, 0xB1, 0x76, 0x5F, 0xB4, 0x28};

inline bool sameMac(const uint8_t* a, const uint8_t* b) { return memcmp(a, b, 6) == 0; }

inline int findName(const Peer* t, const char* name) {
  for (int i = 0; i < MAX_PEERS; i++) if (t[i].name[0] && !strcmp(t[i].name, name)) return i;
  return -1;
}
inline int findMac(const Peer* t, const uint8_t* mac) {
  for (int i = 0; i < MAX_PEERS; i++) if (t[i].name[0] && sameMac(t[i].mac, mac)) return i;
  return -1;
}
inline int countPeers(const Peer* t) {
  int n = 0;
  for (int i = 0; i < MAX_PEERS; i++) if (t[i].name[0]) n++;
  return n;
}
inline void setPeer(Peer& p, const char* name, const uint8_t* mac) {
  memset(&p, 0, sizeof p);
  strncpy(p.name, name, NAME_SIZE - 1);
  memcpy(p.mac, mac, 6);
}

inline bool idOk(const char* s) {
  int n = 0;
  for (; s[n]; n++) {
    if (n >= NAME_SIZE - 1) return false;
    if (!((s[n] >= 'a' && s[n] <= 'z') || (s[n] >= '0' && s[n] <= '9'))) return false;
  }
  return n > 0;
}

// `new` is the tag unknown boards are reported under, so a prop called that could
// not be told apart from them. The two names from before IDs existed belong to
// their own boards only, so a rename can always be undone: `bar` to the bar
// compiled in as entry 0 (`barMac`), `jaw` to the Yeti.
inline bool reserved(const char* id, const uint8_t* mac, const uint8_t* barMac) {
  if (!strcmp(id, "new")) return true;
  if (!strcmp(id, "bar")) return !sameMac(mac, barMac);
  return !strcmp(id, "jaw") && !sameMac(mac, YETI_MAC);
}

inline int hexDigit(char c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  return -1;
}

// Exactly AA:BB:CC:DD:EE:FF, either case.
inline bool parseMac(const char* s, uint8_t* out) {
  if (strlen(s) != 17) return false;
  for (int i = 0; i < 6; i++) {
    int hi = hexDigit(s[i * 3]), lo = hexDigit(s[i * 3 + 1]);
    if (hi < 0 || lo < 0 || (i < 5 && s[i * 3 + 2] != ':')) return false;
    out[i] = (uint8_t)(hi * 16 + lo);
  }
  return true;
}

// One real device: not all zero, not broadcast or multicast.
inline bool unicastMac(const uint8_t* m) {
  if (m[0] & 1) return false;
  for (int i = 0; i < 6; i++) if (m[i]) return true;
  return false;
}

// What `.peer add` should do. `err` is null when it may go ahead.
enum AddKind { ADD_NEW, ADD_RENAME, ADD_SAME };
struct AddPlan { AddKind kind; int slot; const char* err; };

inline AddPlan planAdd(const Peer* t, const char* id, const char* macText,
                       const uint8_t* own, uint8_t* mac) {
  AddPlan p = {ADD_NEW, -1, nullptr};
  if (!idOk(id)) { p.err = "bad-id"; return p; }
  if (!parseMac(macText, mac) || !unicastMac(mac) || sameMac(mac, own)) { p.err = "bad-mac"; return p; }
  // Entry 0 always holds the bar compiled into this bridge. It can be renamed (to
  // its `lb` ID, and back to `bar`) like any board, but never moved or dropped.
  if (reserved(id, mac, t[0].mac)) { p.err = "reserved"; return p; }

  int byMac = findMac(t, mac), byName = findName(t, id);
  if (byName >= 0 && byName != byMac) { p.err = "name-used"; return p; }
  if (byMac >= 0) {
    p.slot = byMac;
    p.kind = (byName == byMac) ? ADD_SAME : ADD_RENAME;
    return p;
  }
  for (int i = 1; i < MAX_PEERS; i++) if (!t[i].name[0]) { p.slot = i; return p; }
  p.err = "full";
  return p;
}

// What is kept in flash: one blob, so a power cut leaves the old list or the new
// one and never half of each. All bytes, so no padding. Changing MAX_PEERS or
// NAME_SIZE changes its size, and an old blob is then refused as unreadable.
struct SavedPeers {
  uint8_t version;
  Peer    peer[MAX_PEERS];
};
static const uint8_t SAVED_VERSION = 1;

// Fill `t` from a saved blob, or return false and leave it alone. Entry 0's MAC
// always comes from the firmware, so a new bar's MAC takes effect when this is
// flashed. Its saved NAME is kept (v3: the bar can be renamed), but only if it was
// saved for that same MAC; otherwise it is `bar` again. v2 never read that name, so
// a rollback to v2 calls it `bar`, and the box must see that as a mismatch.
inline bool loadPeers(const SavedPeers& s, const uint8_t* barMac, Peer* t) {
  if (s.version != SAVED_VERSION) return false;
  Peer fresh[MAX_PEERS];
  memset(fresh, 0, sizeof fresh);
  const Peer& b = s.peer[0];
  bool keep = memchr(b.name, 0, NAME_SIZE) && idOk(b.name) && sameMac(b.mac, barMac)
              && !reserved(b.name, b.mac, barMac);
  setPeer(fresh[0], keep ? b.name : "bar", barMac);
  for (int i = 1; i < MAX_PEERS; i++) {
    const Peer& p = s.peer[i];
    if (!p.name[0]) continue;
    if (!memchr(p.name, 0, NAME_SIZE) || !idOk(p.name) || !unicastMac(p.mac)) return false;
    if (reserved(p.name, p.mac, barMac) || findName(fresh, p.name) >= 0) return false;
    if (sameMac(p.mac, barMac)) continue;              // now the bar itself
    if (findMac(fresh, p.mac) >= 0) return false;
    setPeer(fresh[i], p.name, p.mac);
  }
  memcpy(t, fresh, sizeof fresh);
  return true;
}

// ---------------------------------------------------------------------------
// Boards the bridge does not know.
//
// Their text is never printed, except a `hello` that is exactly
//
//     hello dev=jaw id=<id> alias=<percent-encoded, may be empty> v=2
//
// whose ID belongs to the MAC that sent it. The box reads part of its light-bar
// replies from any line, so an unchecked line could pass for the bar's.

inline bool eat(const char*& p, const char* end, const char* word) {
  int n = (int)strlen(word);
  if (end - p < n || memcmp(p, word, n) != 0) return false;
  p += n;
  return true;
}

// `prefix` + the MAC's bytes from `from` on: 3 is the short ID, 0 the full one.
// `ss` for a servo board, `lb` for a light bar.
inline void macId(const char* prefix, const uint8_t* mac, int from, char* out) {
  static const char* H = "0123456789abcdef";
  *out++ = prefix[0]; *out++ = prefix[1];
  for (int i = from; i < 6; i++) { *out++ = H[mac[i] >> 4]; *out++ = H[mac[i] & 15]; }
  *out = 0;
}

inline bool helloOk(const char* text, int len, const uint8_t* mac) {
  const char* p = text;
  const char* end = text + len;
  // The type and the ID's prefix must agree: a servo board is `ss`, a light bar `lb`.
  const char* prefix;
  if (eat(p, end, "hello dev=jaw id="))      prefix = "ss";
  else if (eat(p, end, "hello dev=bar id=")) prefix = "lb";
  else return false;

  char full[NAME_SIZE], brief[NAME_SIZE];
  macId(prefix, mac, 0, full);
  macId(prefix, mac, 3, brief);
  const char* at = p;
  if (!(eat(p, end, full) && eat(p, end, " alias="))) {
    p = at;
    if (!(eat(p, end, brief) && eat(p, end, " alias="))) return false;
  }

  int bytes = 0;                                       // 32 before encoding
  while (p < end && *p != ' ') {
    if (++bytes > 32) return false;
    char c = *p;
    if (c == '%') {
      if (end - p < 3) return false;
      int hi = hexDigit(p[1]), lo = hexDigit(p[2]);
      if (hi < 0 || lo < 0 || isControl((char)(hi * 16 + lo))) return false;
      p += 3;
    } else {
      bool plain = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9')
                   || c == '-' || c == '_' || c == '.' || c == '~';
      if (!plain) return false;
      p++;
    }
  }
  return eat(p, end, " v=2") && p == end;
}

// How often unknown boards may be reported: once per `perMacMs` each, and
// `perWindow` lines per `windowMs` in total. The list of MACs is a fixed size; when
// it is full the oldest is forgotten, and the total still holds. `hello` and
// `other` get one of these each, so a flood of `other` cannot hide a new board.
struct Limiter {
  struct Seen { uint8_t mac[6]; uint32_t at; bool used; };
  uint32_t perMacMs, windowMs;
  int      perWindow;
  Seen     seen[MAX_PEERS];
  uint32_t windowAt;
  int      inWindow;

  Limiter(uint32_t perMac, uint32_t window, int most)
    : perMacMs(perMac), windowMs(window), perWindow(most), windowAt(0), inWindow(0) {
    memset(seen, 0, sizeof seen);
  }

  bool allow(const uint8_t* mac, uint32_t now) {
    int slot = -1;
    for (int i = 0; i < MAX_PEERS; i++)
      if (seen[i].used && sameMac(seen[i].mac, mac)) { slot = i; break; }
    if (slot >= 0 && now - seen[slot].at < perMacMs) return false;

    if (inWindow && now - windowAt >= windowMs) inWindow = 0;
    if (inWindow >= perWindow) return false;
    if (!inWindow) windowAt = now;
    inWindow++;

    if (slot < 0) {
      slot = 0;
      for (int i = 0; i < MAX_PEERS; i++) {
        if (!seen[i].used) { slot = i; break; }
        if (now - seen[i].at > now - seen[slot].at) slot = i;
      }
    }
    memcpy(seen[slot].mac, mac, 6);
    seen[slot].at = now;
    seen[slot].used = true;
    return true;
  }
};

// Copied out of the radio callbacks, which run in the WiFi task. Nothing else
// happens there: loop() does the lookups and the printing.
struct RxPacket { uint8_t mac[6]; int len; char data[RX_MAX]; };
struct TxResult { uint8_t mac[6]; bool ok; };

// ---------------------------------------------------------------------------
// Pacing.
//
// Two facts from the bar's own firmware decide what is safe here:
//   * ESP-NOW sends are asynchronous. A second queued before the first has
//     completed loses BOTH. So: exactly one send in flight, ever.
//   * The bar holds ONE received line and drops anything that arrives before
//     its loop has taken it. So: back-to-back lines to the SAME peer need a gap.
//
// The old bridge handled both by sleeping 60 ms after every line, which blocked
// everything — a cue for one prop waited behind a position update for another.
// The gap belongs to the RECEIVER, so it is tracked per peer: a line for the jaw
// may go out while the bar is still inside its gap.
//
// 60 ms is the value the bar was proven against, so it stays the default until
// someone MEASURES that less is safe. Track chunks always keep it: that is the
// one operation that must not lose a line, and nothing is gained by hurrying it.

constexpr uint32_t GAP_BULK_MS    = 60;   // "trk ..." and "xfer ..." lines — never tuned away
constexpr uint32_t GAP_DEFAULT_MS = 60;   // everything else; `.gap` changes it

// `xfer` is the show-file transfer planned for phase C2. No board has it yet; it
// is here so that adding it will not need a new bridge.
inline bool isBulk(const char* text) {
  return strncmp(text, "trk ", 4) == 0 || strcmp(text, "trk") == 0
      || strncmp(text, "xfer ", 5) == 0 || strcmp(text, "xfer") == 0;
}

// How long the RECEIVER is left alone after this line. Bulk lines always get the
// proven gap, even if `normalGapMs` has been tuned down.
inline uint32_t gapAfter(const char* text, uint32_t normalGapMs) {
  return isBulk(text) ? GAP_BULK_MS : normalGapMs;
}

// Has `now` reached `t`? Correct across the 49-day millis() wrap.
inline bool reached(uint32_t now, uint32_t t) { return (int32_t)(now - t) >= 0; }

// ---------------------------------------------------------------------------
// The queue. A small FIFO that can be asked "what is the first line I am
// allowed to send right now?" — which is not always the head, because the head
// may belong to a peer that is still inside its gap.
//
// ORDER IS KEPT PER PEER. A later line is only chosen over an earlier one when
// the two are for different peers, so `trk end` can never overtake `trk d`, and
// a cue can never overtake the track it refers to.

struct Slot {
  int      peer;
  uint16_t len;
  char     text[MAX_LINE + 1];
};

struct Queue {
  Slot     slot[QUEUE_SLOTS];
  int      count = 0;

  bool full()  const { return count >= QUEUE_SLOTS; }
  bool empty() const { return count == 0; }

  int countFor(int peer) const {
    int n = 0;
    for (int i = 0; i < count; i++) if (slot[i].peer == peer) n++;
    return n;
  }

  bool push(int peer, const char* text) {
    if (full() || countFor(peer) >= QUEUE_PER_PEER) return false;
    int n = (int)strlen(text);
    if (n > MAX_LINE) return false;
    Slot& s = slot[count++];
    s.peer = peer;
    s.len = (uint16_t)n;
    memcpy(s.text, text, n + 1);
    return true;
  }

  // Index of the first slot whose peer may send at `now`, or -1.
  // `nextAllowed[p]` is the time peer p's gap ends. A peer marked in `blocked`
  // (may be null) is skipped whatever the time.
  int pick(uint32_t now, const uint32_t* nextAllowed, const bool* blocked) const {
    for (int i = 0; i < count; i++) {
      int p = slot[i].peer;
      if (blocked && blocked[p]) continue;
      if (reached(now, nextAllowed[p])) return i;
    }
    return -1;
  }

  // Delete every line for one peer, keeping the rest in order. Returns how many.
  int purge(int peer) {
    int kept = 0;
    for (int i = 0; i < count; i++) {
      if (slot[i].peer == peer) continue;
      if (kept != i) slot[kept] = slot[i];
      kept++;
    }
    int gone = count - kept;
    count = kept;
    return gone;
  }

  // Remove slot i, keeping the rest in order.
  void take(int i, Slot& out) {
    out = slot[i];
    for (int j = i; j < count - 1; j++) slot[j] = slot[j + 1];
    count--;
  }
};

}  // namespace bridge
