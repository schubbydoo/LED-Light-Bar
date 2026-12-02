// Drives the REAL bridge.ino on a PC, against stand-ins for the radio and the
// serial port (test/stubs/). Run with ./run.sh.
//
// This checks the behaviour that matters and cannot be seen by reading: what
// went to WHOM, in what ORDER, and WHEN — including that a line for one prop
// no longer waits behind another's, and that the bar's replies are unchanged.
//
// It does NOT prove the sketch compiles against the real ESP32 core. See
// stubs/Arduino.h.

#include "Arduino.h"
#include "Preferences.h"

uint32_t g_now = 1000;
FakeSerial Serial;
FakeWiFi WiFi;
std::vector<SentPacket> g_sent;
esp_now_send_cb_t g_sendCb = nullptr;
esp_now_recv_cb_t g_recvCb = nullptr;
FakeRadio g_radio;
FakeFlash g_flash;

#include "../bridge.ino"     // the sketch under test, unmodified

#include <cstdio>

static int failures = 0;
#define CHECK(cond) do { if (!(cond)) { \
  printf("FAIL line %d: %s\n--- serial output was:\n%s---\n", __LINE__, #cond, Serial.out.c_str()); \
  failures++; } } while (0)

static bool has(const std::string& s) { return Serial.out.find(s) != std::string::npos; }
static int times(const std::string& s) {
  int n = 0;
  for (size_t p = Serial.out.find(s); p != std::string::npos; p = Serial.out.find(s, p + 1)) n++;
  return n;
}

// Run `ms` milliseconds. The fake radio reports each send's outcome one
// millisecond after it was made, as the real one does within a few.
enum Ack { ACK_OK, ACK_FAIL, ACK_NONE };
static size_t acked = 0;
static void report(const uint8_t* mac, bool ok) {
  uint8_t m[6];
  memcpy(m, mac, 6);
  esp_now_send_info_t info = {};
  info.des_addr = m;
  g_sendCb(&info, ok ? ESP_NOW_SEND_SUCCESS : ESP_NOW_SEND_FAIL);
  memset(m, 0xEE, 6);                          // the pointer is only good inside the callback
}
static void pump(int ms, Ack mode = ACK_OK) {
  for (int t = 0; t < ms; t++) {
    loop();                                    // includes delay(1)
    while (acked < g_sent.size()) {
      acked++;
      if (mode == ACK_NONE) continue;
      report(g_sent[acked - 1].mac, mode == ACK_OK);
    }
  }
}
static void fresh() {                          // quiet the bridge between scenarios
  pump(300);
  g_sent.clear(); acked = 0; Serial.out.clear();
}
static bool toMac(const SentPacket& p, int peer) { return memcmp(p.mac, peers[peer].mac, 6) == 0; }

static void cmd(const std::string& line) { Serial.feed(line + "\n"); pump(5); }
static void hear(const uint8_t* mac, const std::string& text) {
  uint8_t m[6];
  memcpy(m, mac, 6);
  esp_now_recv_info_t ri = {};
  ri.src_addr = m;
  g_recvCb(&ri, (const uint8_t*)text.data(), (int)text.size());
}

// What a power cycle does: everything in RAM is lost, and `g_flash` is not.
static void reboot() {
  Serial.in.clear(); Serial.inPos = 0; Serial.room = -1; Serial.begun = false;
  g_sent.clear(); acked = 0;
  int n = g_radio.inits, d = g_radio.deinits;
  bool fi = g_radio.failInit, fa = g_radio.failAdd;
  g_radio = FakeRadio();
  g_radio.inits = n; g_radio.deinits = d; g_radio.failInit = fi; g_radio.failAdd = fa;
  queue.count = 0;
  inFlight = false;
  memset(owed, 0, sizeof owed);
  memset(nextAllowed, 0, sizeof nextAllowed);
  memset(radioOk, 0, sizeof radioOk);
  memset(sentOk, 0, sizeof sentOk);
  memset(sentFail, 0, sizeof sentFail);
  memset(peers, 0, sizeof peers);
  rxHead = rxCount = resultHead = resultCount = 0;
  radioUp = listSaved = listUnreadable = false;
  listAt = -1;
  gapMs = bridge::GAP_DEFAULT_MS;
  helloLimit = bridge::Limiter(10000, 10000, 8);
  otherLimit = bridge::Limiter(30000, 10000, 4);
  Serial.out.clear();
  setup();
}

static const char* YETI = "44:B1:76:5F:B4:28";
static const uint8_t NEWB[6] = {0x02, 0x11, 0x22, 0x33, 0x44, 0x55};      // ss334455
static const char* NEWB_S = "02:11:22:33:44:55";
static const char* NEWB_HELLO = "hello dev=jaw id=ss334455 alias= v=2";

static void scenario_boot() {
  setup();
  CHECK(has("    jaw  44:B1:76:5F:B4:28\r\n"));
  CHECK(has("  * bar  F0:9E:9E:B2:A8:28\r\n"));
  CHECK(g_radio.peers.size() == 2);
  CHECK(Serial.txBuf == 4096 && Serial.rxBuf == 1024 && !Serial.sizedLate);
  CHECK(g_flash.puts == 1);                    // the starting list is saved, once
  reboot();
  CHECK(g_flash.puts == 1);
  CHECK(has("jaw  44:B1:76:5F:B4:28") && !has("UNREADABLE") && !has("could not"));
}

static void scenario_default_goes_to_bar_unchanged() {
  fresh();
  Serial.feed("amb water\n");
  pump(100);
  CHECK(g_sent.size() == 1);
  CHECK(g_sent[0].data == "amb water");
  CHECK(toMac(g_sent[0], 0));
  // The bar's reply is exactly what the old bridge printed — no suffix.
  CHECK(Serial.out == "-> ok\r\n");
}

static void scenario_unknown_and_empty() {
  fresh();
  Serial.feed("@owl st\n@bar\n");
  pump(100);
  CHECK(g_sent.empty());
  CHECK(has("unknown prop @owl"));
  CHECK(has("known: bar jaw"));
  CHECK(has("nothing to send after the @name"));
}

static void scenario_one_prop_does_not_wait_for_another() {
  fresh();
  // Bar's track chunks, and a cue for the jaw queued BEHIND them.
  Serial.feed("trk d 1 A\n@jaw cue 5 0 0\ntrk d 2 B\ntrk end\n");
  pump(400);

  CHECK(g_sent.size() == 4);
  if (g_sent.size() == 4) {
    CHECK(g_sent[0].data == "trk d 1 A" && toMac(g_sent[0], 0));
    // THE POINT: the jaw's cue goes out at once, not 60 ms later behind the bar.
    CHECK(g_sent[1].data == "cue 5 0 0" && toMac(g_sent[1], 1));   // prefix stripped
    CHECK(g_sent[1].at - g_sent[0].at <= 5);
    // The bar's lines stay in order and keep the proven 60 ms spacing.
    CHECK(g_sent[2].data == "trk d 2 B" && toMac(g_sent[2], 0));
    CHECK(g_sent[3].data == "trk end"   && toMac(g_sent[3], 0));
    CHECK(g_sent[2].at - g_sent[0].at >= 60);
    CHECK(g_sent[3].at - g_sent[2].at >= 60);
  }
  CHECK(has("-> ok @jaw"));                    // the jaw's reply is tagged...
  CHECK(has("-> ok\r\n"));                     // ...the bar's is not
}

static void scenario_bar_alone_keeps_60ms() {
  fresh();
  Serial.feed("st\nst\nst\n");
  pump(400);
  CHECK(g_sent.size() == 3);
  if (g_sent.size() == 3) {
    CHECK(g_sent[1].at - g_sent[0].at >= 60);
    CHECK(g_sent[2].at - g_sent[1].at >= 60);
  }
}

static void scenario_gap_tuning() {
  fresh();
  Serial.feed(".gap 10\n");
  pump(5);
  CHECK(has("-> gap 10 ms (trk lines stay at 60)"));

  Serial.out.clear();
  Serial.feed("st\nst\n");
  pump(100);
  CHECK(g_sent.size() == 2);
  if (g_sent.size() == 2) {
    CHECK(g_sent[1].at - g_sent[0].at >= 10);
    CHECK(g_sent[1].at - g_sent[0].at < 60);   // actually faster
  }

  fresh();
  Serial.feed("trk d 1 A\ntrk d 2 B\n");        // bulk is never hurried
  pump(300);
  CHECK(g_sent.size() == 2);
  if (g_sent.size() == 2) CHECK(g_sent[1].at - g_sent[0].at >= 60);

  fresh();
  Serial.feed(".gap 5000\n.gap -3\n.gap 60\n");
  pump(10);
  CHECK(has("gap must be 0..1000 ms"));
  CHECK(has("-> gap 60 ms"));
}

static void scenario_failures_are_reported_per_prop() {
  fresh();
  Serial.feed("@jaw st\n");
  pump(100, ACK_FAIL);
  CHECK(has("-> DELIVERY FAILED @jaw"));

  fresh();
  Serial.feed("st\n");
  pump(100, ACK_FAIL);
  CHECK(has("-> DELIVERY FAILED — prop off"));      // the bar: no @tag
  CHECK(!has("@bar"));
}

static void scenario_missing_callback_does_not_wedge() {
  fresh();
  Serial.feed("st\n");
  pump(250, ACK_NONE);
  CHECK(has("NO SEND CALLBACK"));
  // ...and the bridge recovers: the next line still goes out.
  Serial.out.clear(); g_sent.clear(); acked = 0;
  Serial.feed("st\n");
  pump(500, ACK_OK);
  CHECK(g_sent.size() == 1);
  CHECK(has("-> ok"));
}

static void scenario_long_lines_refused_not_clipped() {
  fresh();
  std::string ok240(240, 'a');
  Serial.feed(ok240 + "\n");
  pump(100);
  CHECK(g_sent.size() == 1 && g_sent[0].data.size() == 240);     // exactly the cap: fine

  fresh();
  Serial.feed(std::string(241, 'a') + "\n");
  pump(100);
  CHECK(g_sent.empty());                                         // not sent as a stump
  CHECK(has("line too long (241 > 240)"));

  fresh();
  Serial.feed("@jaw " + ok240 + "\n");                           // prefix does not count
  pump(100);
  CHECK(g_sent.size() == 1 && g_sent[0].data.size() == 240 && toMac(g_sent[0], 1));

  fresh();
  Serial.feed(std::string(400, 'a') + "\n");                     // overflows the buffer
  pump(100);
  CHECK(g_sent.empty());
  CHECK(has("line too long"));
}

static void scenario_queue_full_is_loud() {
  fresh();
  std::string burst;
  for (int i = 0; i < 20; i++) burst += "st\n";
  Serial.feed(burst);
  loop();                                    // takes all 20 before anything can drain
  CHECK(times("-> bridge queue full, line dropped\r\n") == 4);   // 16 each; the other 4 refused
  pump(3000);                                // drain so later scenarios start clean
}

static void scenario_inbound_is_tagged_by_sender() {
  fresh();
  const uint8_t other[6] = {2, 2, 3, 4, 5, 6};
  hear(peers[0].mac, "ack st");
  hear(peers[1].mac, "ack st");
  hear(other, "st amb=fire trk ok ack set yellow jaw> ev sensor 1 1 5");
  CHECK(Serial.out.empty());                   // the callback itself prints nothing
  int w = Serial.writes;
  loop();
  // An unknown board is never shown as the bar, and its text is never shown at all.
  CHECK(Serial.out == "bar> ack st\r\njaw> ack st\r\nnew> 02:02:03:04:05:06 other\r\n");
  CHECK(Serial.writes - w == 3);               // one write per line
}

static void scenario_inbound_cannot_fake_a_line() {
  fresh();
  hear(peers[1].mac, std::string("hi\r\nbar> st amb=fire\x01\0!", 23));
  loop();
  CHECK(Serial.out == "jaw> hi??bar> st amb=fire??" "!\r\n");

  fresh();
  hear(NEWB, std::string("hello dev=jaw id=ss334455 alias=x\nbar> y v=2"));
  loop();
  CHECK(Serial.out == "new> 02:11:22:33:44:55 other\r\n");
}

static void scenario_inbound_limits() {
  fresh();
  uint32_t lost0 = rxLost, long0 = rxTooLong;
  hear(peers[1].mac, std::string(250, 'a'));
  hear(peers[1].mac, std::string(251, 'b'));   // refused whole, not cut short
  hear(peers[1].mac, std::string(1470, 'c'));
  hear(peers[1].mac, "");
  loop();
  CHECK(Serial.out == "jaw> " + std::string(250, 'a') + "\r\n");
  CHECK(rxTooLong == long0 + 2 && rxLost == lost0);

  fresh();
  for (int i = 0; i < 20; i++) hear(peers[1].mac, "n" + std::to_string(i) + ".");
  loop();
  CHECK(times("jaw> n") == 16 && has("n0.") && has("n15.") && !has("n16."));   // in order, oldest kept
  CHECK(rxLost == lost0 + 4);
  cmd(".stats");
  CHECK(has("received: lost " + std::to_string(rxLost) + "  too long " + std::to_string(rxTooLong)));
}

static void scenario_new_boards() {
  reboot(); fresh();
  g_now += 60000;
  hear(NEWB, NEWB_HELLO);
  loop();
  CHECK(Serial.out == std::string("new> ") + NEWB_S + " " + NEWB_HELLO + "\r\n");

  Serial.out.clear();
  hear(NEWB, NEWB_HELLO); loop();              // again at once: limited
  CHECK(Serial.out.empty());
  g_now += 10000;
  hear(NEWB, NEWB_HELLO); loop();
  CHECK(times("new> ") == 1);

  // A flood of strangers is capped, and does not hide a real hello.
  g_now += 60000; Serial.out.clear();
  uint32_t hidden = unknownHidden;
  for (int i = 0; i < 100; i++) {
    uint8_t m[6] = {2, 9, 9, 9, 9, (uint8_t)i};
    hear(m, "noise"); loop();
  }
  hear(NEWB, NEWB_HELLO); loop();
  CHECK(times(" other\r\n") == 4 && times(" hello ") == 1);
  CHECK(unknownHidden == hidden + 96);

  // A short ID that is already in use is still passed on, so the box can add
  // that board under its full ID.
  g_now += 60000; Serial.out.clear();
  const uint8_t twin[6] = {0x02, 0xAA, 0xAA, 0x5F, 0xB4, 0x28};
  cmd(std::string(".peer add ss5fb428 ") + YETI);
  hear(twin, "hello dev=jaw id=ss5fb428 alias= v=2"); loop();
  CHECK(has("new> 02:AA:AA:5F:B4:28 hello dev=jaw id=ss5fb428 alias= v=2\r\n"));
  cmd(".peer add ss5fb428 02:AA:AA:5F:B4:28");
  CHECK(has("-> peer err name-used ss5fb428"));
  cmd(".peer add ss02aaaa5fb428 02:AA:AA:5F:B4:28");
  CHECK(has("-> peer ok add ss02aaaa5fb428 02:AA:AA:5F:B4:28"));

  // A board we know keeps its own tag, and its hello is never held back.
  Serial.out.clear();
  for (int i = 0; i < 5; i++) { hear(twin, "hello dev=jaw id=ss5fb428 alias= v=2"); loop(); }
  CHECK(times("ss02aaaa5fb428> hello dev=jaw") == 5 && !has("new>"));

  cmd(".peer drop ss02aaaa5fb428");
  cmd(std::string(".peer add jaw ") + YETI);
}

static void scenario_add_list_drop() {
  reboot(); fresh();
  int puts = g_flash.puts;
  cmd(".ver");
  CHECK(Serial.out == "-> bridge v=3 peers=2/16 line=240\r\n");

  Serial.out.clear();
  cmd(".peer add ss334455 02:11:22:33:44:55");
  CHECK(Serial.out == "-> peer ok add ss334455 02:11:22:33:44:55\r\n");
  CHECK(g_flash.puts == puts + 1 && g_radio.has(NEWB));

  Serial.out.clear();
  cmd("  .peer   add  ss334455 02:11:22:33:44:55  ");          // again: fine, and no flash write
  CHECK(Serial.out == "-> peer ok add ss334455 02:11:22:33:44:55\r\n");
  CHECK(g_flash.puts == puts + 1);

  fresh();
  cmd("@ss334455 pair ss334455");
  CHECK(g_sent.size() == 1 && g_sent[0].data == "pair ss334455" && !memcmp(g_sent[0].mac, NEWB, 6));
  CHECK(Serial.out == "-> ok @ss334455\r\n");
  Serial.out.clear();
  hear(NEWB, "paired ss334455"); loop();
  CHECK(Serial.out == "ss334455> paired ss334455\r\n");

  Serial.out.clear();
  cmd(".peer list");
  CHECK(Serial.out == "-> peer bar F0:9E:9E:B2:A8:28\r\n-> peer jaw 44:B1:76:5F:B4:28\r\n"
                      "-> peer ss334455 02:11:22:33:44:55\r\n-> peers end n=3\r\n");

  reboot();                                                    // it was saved
  CHECK(has("ss334455  02:11:22:33:44:55") && g_radio.has(NEWB));

  fresh();
  cmd(".peer drop ss334455");
  CHECK(Serial.out == "-> peer ok drop ss334455\r\n");
  CHECK(!g_radio.has(NEWB));
  cmd("@ss334455 st");
  CHECK(has("unknown prop @ss334455") && g_sent.empty());
  cmd(".peer drop ss334455");
  CHECK(has("-> peer err unknown ss334455"));

  Serial.out.clear();
  cmd(".peer add bar 02:00:00:00:00:01"); cmd(".peer add jaw F0:9E:9E:B2:A8:28");
  cmd(".peer add jaw 02:00:00:00:00:01"); cmd(".peer drop bar"); cmd(".peer add new 02:00:00:00:00:01");
  CHECK(times("-> peer err reserved") == 5);
  cmd(".peer add x F0:9E:9E:B2:3D:38");                        // the bridge's own MAC
  CHECK(has("-> peer err bad-mac x"));
  cmd(".peer add X 02:00:00:00:00:01");
  CHECK(has("-> peer err bad-id X"));
  Serial.out.clear();
  cmd(".peer"); cmd(".peer add x"); cmd(".peer list all"); cmd(".peer add x 02:00:00:00:00:01 y z"); cmd(".peer nope");
  CHECK(times("-> peer err usage") == 5);
  cmd(".peerx"); cmd(".version");
  CHECK(times("-> unknown bridge command") == 2);
  CHECK(bridge::countPeers(peers) == 2);
}

static void scenario_rename_and_back() {
  reboot(); fresh();
  cmd(std::string(".peer add ss5fb428 ") + YETI);
  CHECK(Serial.out == "-> peer ok add ss5fb428 44:B1:76:5F:B4:28\r\n");
  CHECK(bridge::countPeers(peers) == 2 && g_radio.peers.size() == 2);

  Serial.out.clear();
  hear(bridge::YETI_MAC, "ack st"); loop();
  CHECK(Serial.out == "ss5fb428> ack st\r\n");               // one tag, the new one
  cmd("@jaw st");
  CHECK(has("unknown prop @jaw") && g_sent.empty());           // and only the new route
  cmd("@ss5fb428 st");
  CHECK(g_sent.size() == 1 && toMac(g_sent[0], 1));

  reboot();
  CHECK(has("ss5fb428  44:B1:76:5F:B4:28") && !has("jaw"));

  fresh();
  cmd(std::string(".peer add jaw ") + YETI);
  cmd("@jaw st");
  CHECK(has("-> peer ok add jaw") && has("-> ok @jaw"));
  reboot();
  CHECK(has("jaw  44:B1:76:5F:B4:28") && !has("ss5fb428"));
}

// v3: the bar (entry 0) is renamed like any board, keeps its place, survives a
// restart, and is never dropped. A line with no `@` still reaches it.
static void scenario_bar_rename_and_back() {
  reboot();
  std::string before = g_flash.data["bridge/peers"];
  Serial.out.clear();
  cmd(".peer add lbb2a828 F0:9E:9E:B2:A8:28");
  CHECK(Serial.out == "-> peer ok add lbb2a828 F0:9E:9E:B2:A8:28\r\n");
  CHECK(bridge::findName(peers, "lbb2a828") == 0 && bridge::findName(peers, "bar") < 0);
  CHECK(g_radio.has(BAR_MAC) && g_flash.data["bridge/peers"] != before);

  reboot();                                                     // it was saved
  Serial.out.clear(); cmd(".peer list");
  CHECK(Serial.out.find("-> peer lbb2a828 F0:9E:9E:B2:A8:28\r\n") == 0);   // always the first line
  CHECK(has("-> peers end n=2"));

  fresh(); cmd("@lbb2a828 st"); pump(5);
  CHECK(has("-> ok @lbb2a828") && g_sent.size() == 1 && toMac(g_sent[0], 0));
  fresh(); cmd("st"); pump(5);                                // no `@`: entry 0, whatever its name
  CHECK(has("-> ok @lbb2a828\r\n") && g_sent.size() == 1 && toMac(g_sent[0], 0));   // tagged once renamed
  fresh(); cmd("@bar st");
  CHECK(has("unknown prop @bar") && g_sent.empty());
  fresh(); hear(BAR_MAC, "st amb=fire"); loop();
  CHECK(has("lbb2a828> st amb=fire\r\n"));
  Serial.out.clear(); cmd(".stats");
  CHECK(has("lbb2a828 ok"));

  Serial.out.clear();
  cmd(".peer drop lbb2a828"); cmd(".peer add bar 02:00:00:00:00:01");
  CHECK(times("-> peer err reserved") == 2 && bridge::findName(peers, "lbb2a828") == 0);

  Serial.out.clear();
  cmd(".peer add bar F0:9E:9E:B2:A8:28");                       // the undo
  CHECK(Serial.out == "-> peer ok add bar F0:9E:9E:B2:A8:28\r\n");
  CHECK(g_flash.data["bridge/peers"] == before);
  reboot();
  CHECK(bridge::findName(peers, "bar") == 0);
  fresh(); cmd("st"); pump(5);
  CHECK(Serial.out == "-> ok\r\n");                            // exactly as before the rename
}

static void scenario_dropped_jaw_stays_dropped() {
  reboot(); fresh();
  cmd(".peer drop jaw");
  CHECK(has("-> peer ok drop jaw"));
  reboot();
  CHECK(!has("jaw") && bridge::countPeers(peers) == 1 && g_radio.peers.size() == 1);
  fresh();
  cmd("st");
  CHECK(Serial.out == "-> ok\r\n");                          // the bar is untouched
  cmd(std::string(".peer add jaw ") + YETI);
  CHECK(has("-> peer ok add jaw"));
}

static void scenario_drop_deletes_queued_lines() {
  reboot(); fresh();
  cmd(".peer add ss334455 02:11:22:33:44:55");
  int slot = bridge::findName(peers, "ss334455");
  fresh();
  Serial.feed("@ss334455 one\n");
  pump(5);                                                     // sent and reported: now in its gap
  Serial.feed("@ss334455 go 1 2\n@ss334455 go 2 2\n@jaw st\n@jaw two\n.peer drop ss334455\n"
              ".peer add ss000007 02:00:00:00:00:07\n");
  pump(400);
  CHECK(has("-> 2 queued line(s) deleted @ss334455\r\n-> peer ok drop ss334455\r\n"));
  CHECK(bridge::findName(peers, "ss000007") == slot);          // the very same entry...
  CHECK(toMac(g_sent.back(), 1));
  CHECK(g_sent.size() == 3);                                   // one, st, two
  for (size_t i = 0; i < g_sent.size(); i++) {
    CHECK(g_sent[i].data.compare(0, 2, "go") != 0);            // ...never got the old lines
    CHECK(!toMac(g_sent[i], slot));
  }
  CHECK(sentOk[slot] == 0 && sentFail[slot] == 0);
  cmd(".peer drop ss000007");
}

static void scenario_no_changes_while_busy() {
  reboot(); fresh();
  Serial.feed("@jaw st\n");
  loop();                                                      // in flight, no report yet
  CHECK(g_sent.size() == 1 && inFlight);
  acked = 1;
  Serial.feed(std::string(".peer drop jaw\n.peer add ss5fb428 ") + YETI + "\n");
  Serial.feed(std::string(".peer add jaw ") + YETI + "\n");   // changes nothing, so it is allowed
  loop();
  CHECK(has("-> peer err busy jaw") && has("-> peer err busy ss5fb428") && has("-> peer ok add jaw"));
  CHECK(bridge::findName(peers, "jaw") == 1);

  pump(210, ACK_NONE);                                         // timed out: a report is still owed
  CHECK(has("NO SEND CALLBACK — radio did not report; treating as failed @jaw"));
  Serial.out.clear();
  cmd(".peer drop jaw");
  CHECK(has("-> peer err busy jaw"));
  report(bridge::YETI_MAC, true);
  pump(2);
  cmd(std::string(".peer add ss5fb428 ") + YETI);
  CHECK(has("-> peer ok add ss5fb428"));
  cmd(std::string(".peer add jaw ") + YETI);
}

static void scenario_failed_changes_are_undone() {
  reboot(); fresh();
  std::string flash = g_flash.data["bridge/peers"];
  bridge::Peer before[bridge::MAX_PEERS];
  memcpy(before, peers, sizeof peers);
  #define UNCHANGED() (!memcmp(before, peers, sizeof peers) && g_flash.data["bridge/peers"] == flash \
                       && g_radio.peers.size() == 2 && g_radio.has(bridge::YETI_MAC))

  for (int how = 0; how < 2; how++) {
    bool& broken = how ? g_flash.failBegin : g_flash.failPut;
    broken = true;
    Serial.out.clear();
    cmd(".peer add ss334455 02:11:22:33:44:55");
    CHECK(has("-> peer err save ss334455") && UNCHANGED());
    cmd(std::string(".peer add ss5fb428 ") + YETI);
    CHECK(has("-> peer err save ss5fb428") && UNCHANGED());
    cmd(".peer drop jaw");
    CHECK(has("-> peer err save jaw") && UNCHANGED());
    CHECK(!has("peer ok"));
    broken = false;
  }

  g_radio.failAdd = true;
  cmd(".peer add ss334455 02:11:22:33:44:55");
  CHECK(has("-> peer err radio ss334455") && UNCHANGED());
  g_radio.failAdd = false;

  g_radio.failDel = true;
  cmd(".peer drop jaw");
  CHECK(has("-> peer err radio jaw") && UNCHANGED());

  // The save fails AND the radio will not let go of the new board. Whoever gets
  // that empty entry next must still be registered itself.
  g_flash.failPut = true;
  cmd(".peer add ss334455 02:11:22:33:44:55");
  CHECK(!memcmp(before, peers, sizeof peers));
  g_flash.failPut = g_radio.failDel = false;
  cmd(".peer add ss000007 02:00:00:00:00:07");
  const uint8_t seven[6] = {2, 0, 0, 0, 0, 7};
  CHECK(has("-> peer ok add ss000007") && g_radio.has(seven));
  cmd(".peer drop ss000007");

  fresh();
  cmd("@jaw st");
  CHECK(has("-> ok @jaw"));                                    // and the Yeti still works
}

static void scenario_storage_trouble_at_boot() {
  std::string good = g_flash.data["bridge/peers"];

  // Unreadable: start with bar and jaw, say so, and do not write over it.
  g_flash.data["bridge/peers"] = "rubbish";
  reboot();
  CHECK(has("saved list UNREADABLE") && g_flash.data["bridge/peers"] == "rubbish");
  CHECK(bridge::findName(peers, "jaw") == 1);
  cmd(".stats");
  CHECK(has("peer list: saved one UNREADABLE"));
  cmd(std::string(".peer add jaw ") + YETI);                   // repeating an add saves it
  CHECK(has("-> peer ok add jaw") && g_flash.data["bridge/peers"] == good);
  Serial.out.clear(); cmd(".stats");
  CHECK(has("peer list: saved\r\n"));

  // Storage that cannot be opened is not "nothing was ever saved".
  g_flash.failBegin = true;
  reboot();
  CHECK(has("saved list UNREADABLE"));
  fresh(); cmd("st"); cmd("@jaw st");
  CHECK(has("-> ok\r\n") && has("-> ok @jaw\r\n"));
  g_flash.failBegin = false;
  CHECK(g_flash.data["bridge/peers"] == good);

  // A first boot that cannot save still works, and repeating an add saves it.
  g_flash.data.clear(); g_flash.failPut = true;
  reboot();
  CHECK(has("could not save the list"));
  Serial.out.clear();
  cmd(std::string(".peer add jaw ") + YETI);
  CHECK(has("-> peer err save jaw"));                          // never "ok" when it is not saved
  g_flash.failPut = false;
  cmd(std::string(".peer add jaw ") + YETI);
  CHECK(has("-> peer ok add jaw") && g_flash.data["bridge/peers"] == good);
}

static void scenario_full_table_and_long_names() {
  reboot(); fresh();
  for (int i = 0; i < 14; i++) {
    char line[64];
    snprintf(line, sizeof line, ".peer add ss0200000000%02x 02:00:00:00:00:%02X", i, i);
    cmd(line);
  }
  CHECK(times("-> peer ok add") == 14 && g_radio.peers.size() == 16);
  cmd(".peer add ss334455 02:11:22:33:44:55");
  CHECK(has("-> peer err full ss334455"));
  Serial.out.clear();
  cmd(".ver");
  CHECK(has("peers=16/16"));
  cmd("@nobody st");
  CHECK(has("ss02000000000d\r\n"));                           // the whole list of names fits

  // The longest line to the longest name that is allowed.
  cmd(".peer drop ss02000000000d");
  cmd(".peer add a23456789012345 02:11:22:33:44:55");
  fresh();
  cmd("@a23456789012345 " + std::string(240, 'z'));
  CHECK(g_sent.size() == 1 && g_sent[0].data.size() == 240);
  cmd("@a23456789012345 " + std::string(241, 'z'));
  CHECK(has("-> line too long (241 > 240), not sent — split it at the sender @a23456789012345\r\n"));
  cmd("@a23456789012345 " + std::string(500, 'z'));
  CHECK(has("-> line too long, not sent — split it at the sender @a23456789012345\r\n"));
  CHECK(g_sent.size() == 1);

  // The list waits for a slow host, and no command is run half way through it.
  Serial.out.clear();
  Serial.room = 100;
  Serial.feed(".peer list\n.peer drop a23456789012345\n");
  pump(50);
  CHECK(times("-> peer ss") + times("-> peer bar") + times("-> peer jaw") < 16 && !has("end") && !has("drop"));
  for (int i = 0; i < 20; i++) { Serial.room += 60; pump(20); }
  CHECK(has("-> peers end n=16\r\n") && times("\r\n") >= 17);
  Serial.room = -1; pump(20);
  CHECK(Serial.out.find("-> peers end") < Serial.out.find("-> peer ok drop"));

  // A host that stops reading gets an incomplete list, not a stuck bridge.
  fresh();
  uint32_t dropped = usbDropped;
  Serial.room = 100;
  Serial.feed(".peer list\nst\n");
  pump(700);
  CHECK(listAt == -1 && !has("end") && usbDropped > dropped);
  CHECK(g_sent.size() == 1);                                   // and it went on to the next line
  Serial.room = -1;

  g_flash.data.clear();
}

static void scenario_usb_full_loses_whole_lines() {
  reboot(); fresh();
  uint32_t dropped = usbDropped;
  Serial.room = 20;
  hear(peers[1].mac, "a line that is too long to fit");
  hear(peers[1].mac, "short");
  loop();
  CHECK(Serial.out == "jaw> short\r\n");
  CHECK(usbDropped == dropped + 1);
  // write() is still called with no room at all: that is what restarts the output.
  Serial.room = 0;
  int w = Serial.writes;
  hear(peers[1].mac, "x"); loop();
  CHECK(Serial.writes == w + 1);
  Serial.room = -1;
}

static void scenario_control_characters_refused() {
  reboot(); fresh();
  Serial.feed("@jaw pair ss5fb428\r\n"); pump(100);           // line endings are trimmed...
  Serial.feed("  @jaw \t st \t\n");      pump(100);           // ...and so are blanks at the ends
  Serial.feed("amb water\r\n");          pump(100);
  Serial.feed("st\n");                    pump(100);
  CHECK(g_sent.size() == 4);
  if (g_sent.size() == 4) {                                    // exactly these bytes, nothing more
    CHECK(g_sent[0].data == "pair ss5fb428" && g_sent[1].data == "st");
    CHECK(g_sent[2].data == "amb water" && g_sent[3].data == "st");
  }
  fresh();
  Serial.feed("@jaw set\tgain 1\n"); Serial.feed(std::string("@jaw hold 90\0 x\n", 17));
  Serial.feed("set\tyellow 1\n");    Serial.feed(std::string("st\0\n", 4));
  pump(200);
  CHECK(g_sent.empty() && !has("-> ok"));
  CHECK(times("-> control character in line, not sent @jaw\r\n") == 2);
  CHECK(times("-> control character in line, not sent\r\n") == 2);
  Serial.feed("@jaw alias caf\xc3\xa9\n"); pump(100);
  CHECK(g_sent.size() == 1 && g_sent[0].data == "alias caf\xc3\xa9");
}

static void scenario_late_reports() {
  // A report that arrives late is not taken for the next send's result.
  reboot(); fresh();
  uint32_t late = lateReports, restarts = radioRestarts;
  Serial.feed("@jaw one\n");
  pump(205, ACK_NONE);
  CHECK(has("NO SEND CALLBACK") && owed[1]);
  Serial.out.clear();
  Serial.feed("@jaw two\nst\n");
  pump(100);
  CHECK(g_sent.size() == 2 && g_sent[1].data == "st");         // the bar carries on; the jaw waits
  CHECK(Serial.out == "-> ok\r\n");
  report(bridge::YETI_MAC, true);                              // here is the old one
  pump(3, ACK_NONE);
  CHECK(lateReports == late + 1 && !owed[1]);
  CHECK(Serial.out == "-> ok\r\n");                          // it was not printed as "two"'s result
  CHECK(g_sent.size() == 3 && g_sent[2].data == "two");
  report(bridge::YETI_MAC, false);
  pump(2, ACK_NONE);
  CHECK(has("-> DELIVERY FAILED @jaw"));
  CHECK(radioRestarts == restarts);

  // Late from ANOTHER prop while one is in flight: matched by MAC.
  reboot(); fresh();
  Serial.feed("@jaw one\n"); pump(205, ACK_NONE);
  Serial.out.clear();
  Serial.feed("st\n"); pump(1, ACK_NONE);
  CHECK(inFlight && flightPeer == 0);
  report(bridge::YETI_MAC, false); loop();
  CHECK(inFlight && Serial.out.empty());                       // the bar's send is still waiting
  report(BAR_MAC, true); loop();
  CHECK(Serial.out == "-> ok\r\n");

  // It never arrives: ESP-NOW is restarted, everyone is registered again, and the
  // prop gets its next line.
  reboot(); fresh();
  int inits = g_radio.inits;
  Serial.feed("@jaw one\n"); pump(205, ACK_NONE);
  Serial.feed("@jaw two\n"); pump(400);
  CHECK(radioRestarts == restarts + 1 && g_radio.inits == inits + 1 && g_radio.peers.size() == 2);
  CHECK(has("-> ESP-NOW restarted") && has("-> ok @jaw"));
  CHECK(g_sent.size() == 2);

  // A report nobody is waiting for is counted and otherwise ignored.
  fresh();
  uint32_t stray = strayReports;
  report(NEWB, true); report(BAR_MAC, true); pump(2);
  CHECK(strayReports == stray + 2 && Serial.out.empty());
}

static void scenario_radio_fails_to_start() {
  g_radio.failInit = true;
  reboot();
  CHECK(has("ESP-NOW INIT FAILED"));
  fresh();
  Serial.feed("st\n"); pump(100);
  CHECK(has("-> send refused (peer not added?)"));
  cmd(".peer add ss334455 02:11:22:33:44:55");
  CHECK(has("-> peer err radio ss334455"));
  g_radio.failInit = false;
  pump(2500);
  CHECK(radioUp && g_radio.peers.size() == 2);
  fresh(); cmd("@jaw st");
  CHECK(has("-> ok @jaw"));

  // One prop that could not be registered is mended by repeating its add.
  g_radio.failAdd = true;
  reboot();
  CHECK(has("could not add peer jaw"));
  g_radio.failAdd = false;
  cmd(std::string(".peer add jaw ") + YETI);
  fresh(); cmd("@jaw st");
  CHECK(has("-> ok @jaw"));
}

static void scenario_one_prop_cannot_fill_the_queue() {
  reboot(); fresh();
  std::string burst;
  for (int i = 0; i < 20; i++) burst += "@jaw st\n";
  Serial.feed(burst + "cue 5 0 0\n");
  loop();
  CHECK(times("-> bridge queue full, line dropped @jaw\r\n") == 4);
  pump(10);
  bool cue = false;
  for (size_t i = 0; i < g_sent.size(); i++) cue = cue || g_sent[i].data == "cue 5 0 0";
  CHECK(cue);                                                  // the bar's cue still went, at once
  pump(3000);
}

static void scenario_quiet_for_weeks() {
  // A prop that has been sent nothing for 25 days or more must still answer at once.
  reboot(); fresh();
  cmd("@jaw st");
  // 30 days is inside the bad stretch (25 to 50). 60 is past the clock's wrap,
  // where the old bug cannot be seen, so testing only that would miss it.
  const int waits[] = {30, 60};
  for (int w = 0; w < 2; w++) {
    for (int i = 0; i < waits[w]; i++) { g_now += 86400000u; loop(); }
    fresh();
    cmd("@jaw st"); cmd("st");
    CHECK(has("-> ok @jaw") && has("-> ok\r\n"));
  }
  // And a board added on day 30 can be talked to on day 30.
  for (int i = 0; i < 30; i++) { g_now += 86400000u; loop(); }
  cmd(".peer add ss334455 02:11:22:33:44:55");
  cmd("@ss334455 st");
  CHECK(has("-> ok @ss334455"));
  cmd(".peer drop ss334455");
}

static void scenario_local_commands() {
  fresh();
  // The counters are cumulative across every earlier scenario, so check the
  // change this one makes and that the report matches the counters exactly.
  uint32_t bar0 = sentOk[0], jaw0 = sentOk[1];
  Serial.feed("st\n@jaw st\n");
  pump(200);
  CHECK(sentOk[0] == bar0 + 1 && sentOk[1] == jaw0 + 1);
  Serial.out.clear();
  Serial.feed(".stats\n.peers\n.bogus\n");
  pump(5);
  uint32_t ok = sentOk[0] + sentOk[1], fail = sentFail[0] + sentFail[1];
  CHECK(has(("sent ok " + std::to_string(ok) + "  failed " + std::to_string(fail) + "\r\n").c_str()));
  CHECK(has(("  bar ok " + std::to_string(sentOk[0]) + "  failed " + std::to_string(sentFail[0])).c_str()));
  CHECK(has(("  jaw ok " + std::to_string(sentOk[1]) + "  failed " + std::to_string(sentFail[1])).c_str()));
  CHECK(has("* bar  F0:9E:9E:B2:A8:28"));
  CHECK(has("    jaw  44:B1:76:5F:B4:28\r\n"));
  CHECK(has("unknown bridge command"));
}

int main() {
  scenario_boot();
  scenario_default_goes_to_bar_unchanged();
  scenario_unknown_and_empty();
  scenario_one_prop_does_not_wait_for_another();
  scenario_bar_alone_keeps_60ms();
  scenario_gap_tuning();
  scenario_failures_are_reported_per_prop();
  scenario_missing_callback_does_not_wedge();
  scenario_long_lines_refused_not_clipped();
  scenario_queue_full_is_loud();
  scenario_inbound_is_tagged_by_sender();
  scenario_local_commands();
  scenario_inbound_cannot_fake_a_line();
  scenario_inbound_limits();
  scenario_new_boards();
  scenario_add_list_drop();
  scenario_rename_and_back();
  scenario_bar_rename_and_back();
  scenario_dropped_jaw_stays_dropped();
  scenario_drop_deletes_queued_lines();
  scenario_no_changes_while_busy();
  scenario_failed_changes_are_undone();
  scenario_storage_trouble_at_boot();
  scenario_full_table_and_long_names();
  scenario_usb_full_loses_whole_lines();
  scenario_control_characters_refused();
  scenario_late_reports();
  scenario_radio_fails_to_start();
  scenario_one_prop_cannot_fill_the_queue();
  scenario_quiet_for_weeks();
  if (failures) { printf("%d FAILED\n", failures); return 1; }
  printf("all bridge sketch scenarios passed\n");
  return 0;
}
