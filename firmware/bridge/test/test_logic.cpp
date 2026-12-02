// Host-side tests for bridge_logic.h. No board needed:  ./run.sh
#include "../bridge_logic.h"
#include <cstdio>
#include <cstdlib>
#include <string>

using namespace bridge;

static int failures = 0;
#define CHECK(cond) do { if (!(cond)) { printf("FAIL line %d: %s\n", __LINE__, #cond); failures++; } } while (0)

static const char* NAMES[] = {"bar", "jaw"};

static RouteResult R(const char* line, int& peer, const char*& payload) {
  const char* un; int unl;
  return route(line, NAMES, 2, peer, payload, un, unl);
}

static void test_routing() {
  int peer; const char* p;

  // COMPATIBILITY: a line with no prefix is for the bar and is passed through
  // untouched. Everything that worked before the jaw existed depends on this.
  CHECK(R("amb water", peer, p) == ROUTE_OK && peer == 0 && strcmp(p, "amb water") == 0);
  CHECK(R("cue 12 0 40", peer, p) == ROUTE_OK && peer == 0 && strcmp(p, "cue 12 0 40") == 0);
  CHECK(R("trk d 3 AAAA", peer, p) == ROUTE_OK && peer == 0 && strcmp(p, "trk d 3 AAAA") == 0);

  CHECK(R("@jaw cue 12 0 40", peer, p) == ROUTE_OK && peer == 1 && strcmp(p, "cue 12 0 40") == 0);
  CHECK(R("@bar st", peer, p) == ROUTE_OK && peer == 0 && strcmp(p, "st") == 0);
  CHECK(R("@JAW st", peer, p) == ROUTE_OK && peer == 1);            // case-insensitive
  CHECK(R("@jaw    st", peer, p) == ROUTE_OK && strcmp(p, "st") == 0); // extra spaces
  CHECK(R("@jaw\tst", peer, p) == ROUTE_OK && peer == 1);

  // Only the first token is the address; later '@' is ordinary payload.
  CHECK(R("@jaw say @bar", peer, p) == ROUTE_OK && peer == 1 && strcmp(p, "say @bar") == 0);

  const char* un; int unl;
  CHECK(route("@jawx st", NAMES, 2, peer, p, un, unl) == ROUTE_UNKNOWN_PEER);
  CHECK(unl == 4 && strncmp(un, "jawx", 4) == 0);
  CHECK(R("@ st", peer, p) == ROUTE_UNKNOWN_PEER);   // empty name
  CHECK(R("@", peer, p) == ROUTE_UNKNOWN_PEER);
  CHECK(R("@jaw", peer, p) == ROUTE_EMPTY);          // nothing to send
  CHECK(R("@jaw   ", peer, p) == ROUTE_EMPTY);
}

static void test_trim() {
  char a[] = "  st \r\n"; trim(a); CHECK(strcmp(a, "st") == 0);
  char b[] = "st";        trim(b); CHECK(strcmp(b, "st") == 0);
  char c[] = "   ";       trim(c); CHECK(strcmp(c, "") == 0);
  char d[] = "";          trim(d); CHECK(strcmp(d, "") == 0);
  char e[] = "\tset a b"; trim(e); CHECK(strcmp(e, "set a b") == 0);
}

static void test_gap() {
  CHECK(isBulk("trk begin 1 100"));
  CHECK(isBulk("trk d 4 AAAA"));
  CHECK(isBulk("trk end"));
  CHECK(!isBulk("cue 1 0 0"));
  CHECK(!isBulk("trkx"));
  CHECK(isBulk("xfer begin 9") && isBulk("xfer d 1 AA") && isBulk("xfer") && !isBulk("xfers"));
  CHECK(gapAfter("xfer d 1 AA", 0) == GAP_BULK_MS);
  CHECK(gapAfter("cue 1 0 0", 60) == 60);
  CHECK(gapAfter("cue 1 0 0", 10) == 10);          // tuned down: allowed
  CHECK(gapAfter("trk d 1 AA", 10) == GAP_BULK_MS); // ...but never for tracks
  CHECK(gapAfter("trk d 1 AA", 0) == GAP_BULK_MS);
}

static void test_clock_wrap() {
  CHECK(reached(100, 100));
  CHECK(reached(101, 100));
  CHECK(!reached(99, 100));
  // millis() wraps at 2^32. A gap that straddles the wrap must still work.
  uint32_t t = 0xFFFFFFF0u + 60;            // wraps to 44
  CHECK(!reached(0xFFFFFFF0u, t));
  CHECK(!reached(0xFFFFFFFFu, t));
  CHECK(!reached(43, t));
  CHECK(reached(44, t));
  CHECK(reached(100, t));
}

static void test_queue_order_and_pacing() {
  Queue q;
  uint32_t next[MAX_PEERS] = {0};
  Slot s;

  // Bar's chunks queue up; the jaw's cue arrives behind them.
  CHECK(q.push(0, "trk d 1 A"));
  CHECK(q.push(0, "trk d 2 B"));
  CHECK(q.push(1, "cue 5 0 0"));
  CHECK(q.push(0, "trk end"));

  // Everything is allowed at t=1000: strict FIFO.
  int i = q.pick(1000, next, nullptr);
  CHECK(i == 0);
  q.take(i, s);
  CHECK(strcmp(s.text, "trk d 1 A") == 0 && s.peer == 0);
  next[0] = 1000 + 60;     // the bar is now inside its gap

  // THE POINT OF THE CHANGE: the jaw's cue goes next, without waiting for the
  // bar's gap — it was behind two bar lines in the queue.
  i = q.pick(1010, next, nullptr);
  CHECK(i >= 0);
  q.take(i, s);
  CHECK(s.peer == 1 && strcmp(s.text, "cue 5 0 0") == 0);
  next[1] = 1010 + 60;

  // Nothing else is allowed until the bar's gap ends.
  CHECK(q.pick(1030, next, nullptr) == -1);
  CHECK(q.pick(1059, next, nullptr) == -1);

  // And the bar's lines then go out IN ORDER: `trk end` never overtakes `trk d 2`.
  i = q.pick(1060, next, nullptr); CHECK(i == 0);
  q.take(i, s); CHECK(strcmp(s.text, "trk d 2 B") == 0);
  next[0] = 1060 + 60;
  CHECK(q.pick(1100, next, nullptr) == -1);
  i = q.pick(1120, next, nullptr); CHECK(i == 0);
  q.take(i, s); CHECK(strcmp(s.text, "trk end") == 0);
  CHECK(q.empty());
}

static void test_queue_limits() {
  Queue q;
  for (int i = 0; i < QUEUE_PER_PEER; i++) CHECK(q.push(0, "x"));
  CHECK(!q.full());
  CHECK(!q.push(0, "overflow"));       // its share is used up: refused, not lost later
  for (int i = QUEUE_PER_PEER; i < QUEUE_SLOTS; i++) CHECK(q.push(1, "y"));   // others still fit
  CHECK(q.full());
  CHECK(!q.push(2, "overflow"));
  char big[MAX_LINE + 2];
  memset(big, 'a', sizeof(big)); big[MAX_LINE + 1] = 0;
  Queue q2;
  CHECK(!q2.push(0, big));             // 241 characters: too long
  big[MAX_LINE] = 0;
  CHECK(q2.push(0, big));              // exactly 240: fine
}

static void test_queue_purge_and_blocked() {
  Queue q; Slot s;
  uint32_t next[MAX_PEERS] = {0};
  q.push(1, "a1"); q.push(2, "b1"); q.push(1, "a2"); q.push(3, "c1"); q.push(2, "b2");
  bool blocked[MAX_PEERS] = {false};
  blocked[1] = true;
  CHECK(q.pick(1000, next, blocked) == 1);          // peer 1 is skipped, peer 2 is not
  CHECK(q.purge(1) == 2 && q.count == 3);
  CHECK(q.purge(9) == 0);
  q.take(0, s); CHECK(s.peer == 2 && !strcmp(s.text, "b1"));
  q.take(0, s); CHECK(s.peer == 3 && !strcmp(s.text, "c1"));
  q.take(0, s); CHECK(s.peer == 2 && !strcmp(s.text, "b2"));
  CHECK(q.empty());
}

static void test_route_skips_free_entries() {
  const char* names[] = {"bar", "", nullptr, "ss5fb428"};
  int peer; const char* p; const char* un; int unl;
  CHECK(route("@ss5fb428 st", names, 4, peer, p, un, unl) == ROUTE_OK && peer == 3);
  CHECK(route("@ st", names, 4, peer, p, un, unl) == ROUTE_UNKNOWN_PEER);   // not a free entry
}

static bool H(const std::string& s) { return hostLineOk(s.data(), (int)s.size()); }
static void test_host_line() {
  CHECK(H("") && H("st") && H("  st \t") && H("@jaw st") && H("@jaw\tst") && H(" @jaw \t st\t "));
  CHECK(H("@jaw alias caf\xc3\xa9"));                 // accents are not control characters
  CHECK(!H("set\tgain 1") && !H("@jaw set\tgain 1") && !H("@jaw st\x01") && !H("st\x7f"));
  CHECK(!H("@ja\x01w st") && !H(".peer\tlist") && !H("\x1b[A"));
  CHECK(!H(std::string("st\0xx", 5)) && !H(std::string("st\0", 3)) && !H(std::string("\0", 1)));
}

static const uint8_t BAR[6] = {0xF0, 0x9E, 0x9E, 0xB2, 0xA8, 0x28};
static const uint8_t OWN[6] = {0xF0, 0x9E, 0x9E, 0xB2, 0x3D, 0x38};

static void test_ids_and_macs() {
  CHECK(idOk("a") && idOk("ss5fb428") && idOk("ss44b1765fb428") && idOk("123456789012345"));
  CHECK(!idOk("") && !idOk("1234567890123456") && !idOk("SS5") && !idOk("a b") && !idOk("a>") && !idOk("a-b"));
  uint8_t m[6];
  CHECK(parseMac("44:b1:76:5F:B4:28", m) && sameMac(m, YETI_MAC));
  CHECK(!parseMac("44:B1:76:5F:B4", m) && !parseMac("44:B1:76:5F:B4:2G", m));
  CHECK(!parseMac("44-B1-76-5F-B4-28", m) && !parseMac("44:B1:76:5F:B4:281", m) && !parseMac("", m));
  Line l; l.mac(YETI_MAC).c(' ').u(0).c(' ').u(4294967295u);
  CHECK(std::string(l.buf, l.n) == "44:B1:76:5F:B4:28 0 4294967295");
}

static const char* err(const Peer* t, const char* id, const char* mac) {
  uint8_t m[6];
  AddPlan p = planAdd(t, id, mac, OWN, m);
  return p.err ? p.err : "";
}
static void test_plan_add() {
  Peer t[MAX_PEERS];
  memset(t, 0, sizeof t);
  setPeer(t[0], "bar", BAR);
  setPeer(t[1], "jaw", YETI_MAC);
  uint8_t m[6];

  AddPlan p = planAdd(t, "ss5fb428", "44:B1:76:5F:B4:28", OWN, m);
  CHECK(!p.err && p.kind == ADD_RENAME && p.slot == 1);
  p = planAdd(t, "jaw", "44:B1:76:5F:B4:28", OWN, m);
  CHECK(!p.err && p.kind == ADD_SAME && p.slot == 1);
  p = planAdd(t, "ss000001", "02:00:00:00:00:01", OWN, m);
  CHECK(!p.err && p.kind == ADD_NEW && p.slot == 2);

  const char* X = "02:00:00:00:00:01";
  CHECK(!strcmp(err(t, "Bad", X), "bad-id"));
  CHECK(!strcmp(err(t, "a", "nonsense"), "bad-mac"));
  CHECK(!strcmp(err(t, "a", "00:00:00:00:00:00"), "bad-mac"));
  CHECK(!strcmp(err(t, "a", "FF:FF:FF:FF:FF:FF"), "bad-mac"));
  CHECK(!strcmp(err(t, "a", "01:00:5E:00:00:01"), "bad-mac"));
  CHECK(!strcmp(err(t, "a", "F0:9E:9E:B2:3D:38"), "bad-mac"));      // the bridge itself
  CHECK(!strcmp(err(t, "bar", X), "reserved"));
  CHECK(!strcmp(err(t, "new", X), "reserved"));
  CHECK(!strcmp(err(t, "jaw", X), "reserved"));                     // only the Yeti is jaw
  CHECK(!strcmp(err(t, "bar", "44:B1:76:5F:B4:28"), "reserved"));   // not even the Yeti
  CHECK(!strcmp(err(t, "jaw", "F0:9E:9E:B2:A8:28"), "reserved"));   // nor the bar

  // v3: entry 0, the bar, can be renamed in place, and back.
  p = planAdd(t, "bar", "F0:9E:9E:B2:A8:28", OWN, m);
  CHECK(!p.err && p.kind == ADD_SAME && p.slot == 0);
  p = planAdd(t, "lbb2a828", "F0:9E:9E:B2:A8:28", OWN, m);
  CHECK(!p.err && p.kind == ADD_RENAME && p.slot == 0);
  CHECK(!strcmp(err(t, "jaw", "F0:9E:9E:B2:A8:28"), "reserved"));
  CHECK(!strcmp(err(t, "jaw", "f0:9e:9e:b2:a8:28"), "reserved"));
  Peer r[MAX_PEERS];
  memcpy(r, t, sizeof r);
  setPeer(r[0], "lbb2a828", BAR);
  p = planAdd(r, "bar", "F0:9E:9E:B2:A8:28", OWN, m);               // the undo
  CHECK(!p.err && p.kind == ADD_RENAME && p.slot == 0);
  CHECK(!strcmp(err(r, "bar", X), "reserved"));                     // `bar` stays the bar's
  CHECK(!strcmp(err(r, "lbb2a828", X), "name-used"));
  CHECK(!strcmp(err(t, "jaw", "F0:9E:9E:B2:A8:28"), "reserved"));

  setPeer(t[5], "ss000009", (const uint8_t*)"\x02\0\0\0\0\x09");
  CHECK(!strcmp(err(t, "ss000009", X), "name-used"));
  CHECK(!strcmp(err(t, "ss000009", "44:B1:76:5F:B4:28"), "name-used"));

  for (int i = 1; i < MAX_PEERS; i++) {
    uint8_t mm[6] = {2, 0, 0, 1, 0, (uint8_t)i};
    char name[8]; snprintf(name, sizeof name, "p%d", i);
    if (!t[i].name[0]) setPeer(t[i], name, mm);
  }
  CHECK(!strcmp(err(t, "a", X), "full"));
  p = planAdd(t, "ss5fb428", "44:B1:76:5F:B4:28", OWN, m);          // a rename needs no room
  CHECK(!p.err && p.kind == ADD_RENAME);
}

static void test_saved_list() {
  SavedPeers s;
  memset(&s, 0, sizeof s);
  s.version = SAVED_VERSION;
  const uint8_t oldBar[6] = {2, 0, 0, 0, 0, 0x77};
  setPeer(s.peer[0], "bar", oldBar);
  setPeer(s.peer[3], "ss5fb428", YETI_MAC);
  CHECK(sizeof(SavedPeers) == 1 + MAX_PEERS * (NAME_SIZE + 6));      // no padding

  Peer t[MAX_PEERS];
  CHECK(loadPeers(s, BAR, t));
  CHECK(sameMac(t[0].mac, BAR));                                    // from the firmware, not the blob
  CHECK(findName(t, "ss5fb428") == 3 && countPeers(t) == 2);        // and it did not move

  SavedPeers b = s; b.version = 9;                    CHECK(!loadPeers(b, BAR, t));
  b = s; memset(b.peer[4].name, 'a', NAME_SIZE);      CHECK(!loadPeers(b, BAR, t));   // no NUL
  b = s; setPeer(b.peer[4], "x", YETI_MAC);           CHECK(!loadPeers(b, BAR, t));   // same MAC twice
  b = s; setPeer(b.peer[4], "ss5fb428", oldBar);      CHECK(!loadPeers(b, BAR, t));   // same name twice
  b = s; setPeer(b.peer[4], "new", oldBar);           CHECK(!loadPeers(b, BAR, t));
  b = s; b.peer[4].name[0] = 'x';                     CHECK(!loadPeers(b, BAR, t));   // all-zero MAC
  b = s; setPeer(b.peer[4], "x", BAR);
  CHECK(loadPeers(b, BAR, t) && findName(t, "x") < 0);              // that board is the bar now

  // v3: entry 0's saved name is kept, but only for the bar compiled in.
  CHECK(loadPeers(s, BAR, t) && !strcmp(t[0].name, "bar"));         // saved for another MAC
  b = s; setPeer(b.peer[0], "lbb2a828", BAR);
  CHECK(loadPeers(b, BAR, t) && !strcmp(t[0].name, "lbb2a828") && sameMac(t[0].mac, BAR));
  b = s; setPeer(b.peer[0], "lbb2a828", oldBar);
  CHECK(loadPeers(b, BAR, t) && !strcmp(t[0].name, "bar"));         // a new bar starts as `bar`
  b = s; setPeer(b.peer[0], "Bad", BAR);       CHECK(loadPeers(b, BAR, t) && !strcmp(t[0].name, "bar"));
  b = s; setPeer(b.peer[0], "new", BAR);       CHECK(loadPeers(b, BAR, t) && !strcmp(t[0].name, "bar"));
  b = s; setPeer(b.peer[0], "jaw", BAR);       CHECK(loadPeers(b, BAR, t) && !strcmp(t[0].name, "bar"));
  b = s; memset(b.peer[0].name, 'a', NAME_SIZE); memcpy(b.peer[0].mac, BAR, 6);
  CHECK(loadPeers(b, BAR, t) && !strcmp(t[0].name, "bar"));         // no NUL
  b = s; setPeer(b.peer[0], "ss5fb428", BAR);                       // a name another entry has
  CHECK(!loadPeers(b, BAR, t));
}

static bool HELLO(const std::string& s) { return helloOk(s.data(), (int)s.size(), YETI_MAC); }
static void test_hello() {
  const std::string a = "hello dev=jaw id=ss5fb428 alias=", f = "hello dev=jaw id=ss44b1765fb428 alias=";
  CHECK(HELLO(a + " v=2"));                                         // a new board has no alias
  CHECK(HELLO(f + " v=2"));
  CHECK(HELLO(a + "Tiki%20Eyes v=2") && HELLO(a + "caf%C3%A9 v=2") && HELLO(a + "a-b_c.d~e v=2"));

  std::string enc;
  for (int i = 0; i < 32; i++) enc += "%20";
  CHECK(HELLO(f + enc + " v=2") && (f + enc + " v=2").size() == 138);   // the longest there is
  CHECK(!HELLO(a + enc + "x v=2") && !HELLO(a + std::string(33, 'x') + " v=2"));
  CHECK(HELLO(a + std::string(32, 'x') + " v=2"));

  CHECK(!HELLO("") && !HELLO("hello") && !HELLO(a) && !HELLO(a + "x") && !HELLO(a + " v=2 "));
  CHECK(!HELLO(a + " v=3") && !HELLO(a + " v=22") && !HELLO(a + " v=2\n") && !HELLO(" " + a + " v=2"));
  CHECK(!HELLO("hello dev=jaw id=ss000001 alias= v=2"));            // not the MAC that sent it
  CHECK(!HELLO("hello dev=jaw id=SS5FB428 alias= v=2"));
  CHECK(!HELLO("hello dev=jaw alias= id=ss5fb428 v=2") && !HELLO("hello dev=bar id=ss5fb428 alias= v=2"));
  CHECK(!HELLO(a + "a b v=2") && !HELLO(a + "jaw> v=2") && !HELLO(a + "x\ny v=2") && !HELLO(a + "a=b v=2"));
  CHECK(!HELLO(a + "%0A v=2") && !HELLO(a + "%7F v=2") && !HELLO(a + "%00 v=2"));
  CHECK(!HELLO(a + "% v=2") && !HELLO(a + "%2 v=2") && !HELLO(a + "%GG v=2"));
  CHECK(!helloOk("hello dev=jaw id=ss5fb428 alias=%2", 34, YETI_MAC));   // ends inside an escape

  // v3: a light bar says hello as dev=bar with an `lb` ID. Type and prefix must agree.
  auto BARHELLO = [](const std::string& x) { return helloOk(x.data(), (int)x.size(), BAR); };
  CHECK(BARHELLO("hello dev=bar id=lbb2a828 alias= v=2"));
  CHECK(BARHELLO("hello dev=bar id=lbf09e9eb2a828 alias=Light%20bar v=2"));
  CHECK(!BARHELLO("hello dev=bar id=ssb2a828 alias= v=2") && !BARHELLO("hello dev=jaw id=lbb2a828 alias= v=2"));
  CHECK(!BARHELLO("hello dev=bar id=lb5fb428 alias= v=2"));          // not the MAC that sent it
  CHECK(!BARHELLO("hello dev=lamp id=lbb2a828 alias= v=2") && !BARHELLO("hello dev=ba id=lbb2a828 alias= v=2"));
  // The bridge cannot know a board's type from its MAC: what it checks is that the
  // ID is the sender's own, with the prefix its claimed type uses.
  CHECK(HELLO("hello dev=bar id=lb5fb428 alias= v=2"));
}

static void test_limiter() {
  Limiter l(10000, 10000, 3);
  uint8_t m[6] = {2, 0, 0, 0, 0, 1};
  CHECK(l.allow(m, 5000) && !l.allow(m, 5001) && !l.allow(m, 14999) && l.allow(m, 15000));

  // The total holds however many MACs there are, and far more than it can list.
  Limiter t(10000, 10000, 3);
  int ok = 0;
  for (int i = 0; i < 200; i++) { uint8_t x[6] = {2, 0, 0, 0, 1, (uint8_t)i}; ok += t.allow(x, 100000 + i); }
  CHECK(ok == 3);
  // ...and it starts again in the next window, forgetting the oldest MACs.
  for (int w = 1; w < 20; w++) {
    ok = 0;
    for (int i = 0; i < 10; i++) { uint8_t x[6] = {2, 0, 0, 1, (uint8_t)w, (uint8_t)i}; ok += t.allow(x, 100000 + w * 20000 + i); }
    CHECK(ok == 3);
  }
  // Across the clock's wrap.
  Limiter c(10000, 10000, 3);
  CHECK(c.allow(m, 0xFFFFFF00u) && !c.allow(m, 100) && c.allow(m, 0xFFFFFF00u + 10000));
}

static void test_line() {
  Line l;
  l.clean("a\nb\x7f\tc\0d", 8);
  CHECK(std::string(l.buf, l.n) == "a?b??c?d");
  Line big;
  for (int i = 0; i < 1000; i++) big.c('x');
  CHECK(big.n == (int)sizeof(big.buf) - 2);          // room is kept for the line ending
}

int main() {
  test_queue_purge_and_blocked(); test_route_skips_free_entries(); test_host_line();
  test_ids_and_macs(); test_plan_add(); test_saved_list(); test_hello(); test_limiter(); test_line();
  test_routing(); test_trim(); test_gap(); test_clock_wrap();
  test_queue_order_and_pacing(); test_queue_limits();
  if (failures) { printf("%d FAILED\n", failures); return 1; }
  printf("all bridge logic tests passed\n");
  return 0;
}
