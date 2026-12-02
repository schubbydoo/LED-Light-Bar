// Runs the bar's REAL link.h (pairing, ID, alias, reply queue, which packets are
// taken) against the fakes in stubs/. The groups are ported from the servo board's
// firmware/jaw/test/test_jaw.cpp, so the two boards are held to the same rules.
//
// bar.ino itself needs FastLED and is not compiled here. `mini` below stands in for
// its handleLine() with only what the link depends on: `caps`, the two-line `st`,
// `forget` (which clears the "bar" namespace), quiet track chunks, and an ack for the
// rest. Every boot() runs in its own process, because the state is static. Only saved
// settings pass from one boot to the next, exactly as on a board.
#include "Arduino.h"
#include <functional>
#include <sys/wait.h>
#include <unistd.h>

uint32_t g_now; FakeSerial Serial; int g_pin[64]; int g_crit; uint8_t g_mac[6];
Nvs g_nvs; bool g_nvsBroken, g_nvsWriteFails; int g_idWrites;
FakeFS LittleFS; FakeWiFi WiFi;
std::vector<Sent> g_sent; std::map<std::string, int> g_peers;
bool g_addPeerFails, g_noCallback; int g_pendingCb;
esp_now_send_cb_t g_sendCb; esp_now_recv_cb_t g_recvCb;

#include "../link.h"

// ---- the stand-in for bar.ino
static Preferences paramPrefs;
static void mini(String line, const ident::Origin& from) {
  line.trim();
  if (!line.length()) return;
  int sp = line.indexOf(' ');
  String verb = (sp < 0) ? line : line.substring(0, sp);
  String rest = (sp < 0) ? ""   : line.substring(sp + 1);
  rest.trim();
  if (verb == "caps") { linkReply("caps dev=bar v=1 leds=144 " + idFields()); return; }
  if (linkCommand(verb, rest, from)) return;
  if (verb == "st") {
    // As long as bar.ino's longest `st`: 219 bytes.
    String out = "st amb=fire motion=ambient hue=0 y=0.40 br=110 mA=1185 capped=1 leds=144 perM=144"
                 " breath=1.40 rel=0.180 gain=1.00 flash=0.60 blackout=0.60 px=255,175,40 env=0.00"
                 " lvl=0.00 trk=65535 clip=4294967295 playing@4294967";
    Serial.println(out); linkSend(out);
    linkReply("st " + idFields());
    return;
  }
  if (verb == "save")   { paramPrefs.begin("bar", false); paramPrefs.putUShort("v", 1); paramPrefs.end();
                          linkReply("saved params"); return; }
  if (verb == "forget") { paramPrefs.begin("bar", false); paramPrefs.clear(); paramPrefs.end();
                          linkReply("forgot"); return; }
  if (verb == "trk" && rest.startsWith("d ")) { linkQuiet(); return; }
}
static void setup() { loadIdentity(); linkBegin(); }
static void loop() {
  static String buf;
  static const ident::Origin usbFrom = {ident::FROM_USB, {0, 0, 0, 0, 0, 0}};
  while (Serial.available()) {
    char c = (char)Serial.read();
    if (c == '\n') { mini(buf, usbFrom); buf = ""; } else buf += c;
  }
  linkService(mini);
}

typedef std::vector<uint8_t> Mac;
static const Mac BAR  = {0xF0,0x9E,0x9E,0xB2,0xA8,0x28}, NEWB = {0xF0,0x9E,0x9E,0x01,0x02,0x03};
static const Mac YETI = {0x44,0xB1,0x76,0x5F,0xB4,0x28};
static const Mac BRIDGE = {0xF0,0x9E,0x9E,0xB2,0x3D,0x38}, OTHER = {0xF0,0x9E,0x9E,0x11,0x22,0x33};
static const std::string BCAST(6, '\xFF');
static int bad = 0, checks = 0;
#define CHECK(x) do { checks++; if (!(x)) { bad++; printf("    FAILED line %d: %s\n", __LINE__, #x); } } while (0)

// ---- helpers
static void run(uint32_t ms) {
  for (uint32_t i = 0; i < ms; i++) {
    g_now++;
    while (g_pendingCb) { g_pendingCb--; esp_now_send_info_t si = {nullptr}; g_sendCb(&si, ESP_NOW_SEND_SUCCESS); }
    loop();
  }
}
static void packet(const Mac& from, const std::string& text) {
  Mac f = from; esp_now_recv_info_t ri = {f.data(), nullptr};
  g_recvCb(&ri, (const uint8_t*)text.data(), (int)text.size());
}
static void radio(const Mac& from, const std::string& text, uint32_t ms = 300) { packet(from, text); run(ms); }
static void usb(const std::string& text) { Serial.in += text + "\n"; run(300); }
static int sent(const std::string& what, const Mac* to = nullptr) {    // how many sent lines START with `what`
  int n = 0;
  for (auto& s : g_sent) if (!s.data.compare(0, what.size(), what) && (!to || s.to == key(to->data()))) n++;
  return n;
}
static bool longOk() { for (auto& s : g_sent) if (s.data.size() > 240) return false; return true; }
static bool printed(const char* t) { return Serial.out.find(t) != std::string::npos; }
static void clearLog() { g_sent.clear(); Serial.out.clear(); g_idWrites = 0; }

static const char* NVS_FILE;
static void writeNvs(const Nvs& n) {
  FILE* f = fopen(NVS_FILE, "wb");
  for (auto& ns : n) for (auto& kv : ns.second) for (const std::string* s : {&ns.first, &kv.first, &kv.second}) {
    uint32_t len = s->size(); fwrite(&len, 4, 1, f); fwrite(s->data(), 1, len, f);
  }
  fclose(f);
}
static Nvs readNvs() {
  Nvs n; FILE* f = fopen(NVS_FILE, "rb"); if (!f) return n;
  for (;;) {
    std::string p[3]; uint32_t len;
    for (auto& s : p) {
      if (fread(&len, 4, 1, f) != 1) { fclose(f); return n; }
      s.resize(len); if (len && fread(&s[0], 1, len, f) != len) abort();
    }
    n[p[0]][p[1]] = p[2];
  }
}
static int failures = 0, total = 0;
static void blank() { remove(NVS_FILE); }
static void boot(const char* name, const Mac& mac, std::function<void()> body, std::function<void()> before = nullptr) {
  fflush(stdout);
  pid_t pid = fork();
  if (!pid) {
    memcpy(g_mac, mac.data(), 6);
    g_nvs = readNvs();
    if (before) before();
    setup();
    body();
    CHECK(g_crit == 0);
    CHECK(longOk());
    writeNvs(g_nvs);
    printf("  %s %s (%d checks)\n", bad ? "FAIL" : "ok  ", name, checks);
    fflush(stdout);
    _exit(bad ? 1 : 0);
  }
  int st; waitpid(pid, &st, 0); total++;
  if (!WIFEXITED(st) || WEXITSTATUS(st)) { failures++; if (!WIFEXITED(st)) printf("  CRASH %s\n", name); }
}

// ---- the rules on their own
static void testRules() {
  using namespace ident;
  char b[ALIAS_ENC];
  shortId(BAR.data(), b); CHECK(!strcmp(b, "lbb2a828"));
  fullId(BAR.data(), b);  CHECK(!strcmp(b, "lbf09e9eb2a828"));
  CHECK(ownId(BAR.data(), "lbb2a828") && ownId(BAR.data(), "lbf09e9eb2a828"));
  CHECK(!ownId(BAR.data(), "ssb2a828") && !ownId(BAR.data(), "LBB2A828") && !ownId(BAR.data(), "lbb2a82"));
  CHECK(!ownId(BAR.data(), ""));
  encodeAlias("Tiki Fire", b);        CHECK(!strcmp(b, "Tiki%20Fire"));
  encodeAlias("a st=1 bar>%", b);     CHECK(!strcmp(b, "a%20st%3D1%20bar%3E%25"));
  std::string l240(240, 'x'), l241(241, 'x');
  CHECK(clipLen(l240.c_str(), 240) == 240 && clipLen(l241.c_str(), 241) == 240);

  // Which packets are taken: the line first, then the sender, then the buffer.
  using namespace barlink;
  Pairing paired = atBoot(NEVER_SAVED, Pairing(), BAR.data());
  Pairing loose  = atBoot(NEVER_SAVED, Pairing(), NEWB.data());
  CHECK(paired.paired == 1 && !memcmp(paired.bridge, BRIDGE.data(), 6) && !strcmp(paired.id, "lbb2a828"));
  CHECK(loose.paired == 0 && !strcmp(loose.id, "lb010203"));
  const uint8_t* st = (const uint8_t*)"st";
  CHECK(judge(paired, false, BRIDGE.data(), st, 2, false) == RX_TAKE);
  CHECK(judge(paired, false, YETI.data(), st, 2, false) == RX_NOT_BRIDGE);
  CHECK(judge(paired, false, nullptr, st, 2, false) == RX_NOT_BRIDGE);
  CHECK(judge(paired, true, BRIDGE.data(), st, 2, false) == RX_NOT_BRIDGE);     // unpairing
  for (int i = 0; i < 6; i++) {                     // one differing byte is a different sender
    Mac near = BRIDGE; near[i] ^= 1;
    CHECK(judge(paired, false, near.data(), st, 2, false) == RX_NOT_BRIDGE);
  }
  CHECK(judge(paired, false, YETI.data(), st, 2, true) == RX_NOT_BRIDGE);
  CHECK(judge(paired, false, BRIDGE.data(), st, 2, true) == RX_BUSY);
  CHECK(judge(paired, false, BRIDGE.data(), (const uint8_t*)l240.data(), 240, false) == RX_TAKE);
  CHECK(judge(paired, false, BRIDGE.data(), (const uint8_t*)l241.data(), 241, false) == RX_BAD_LENGTH);
  CHECK(judge(paired, false, BRIDGE.data(), st, 0, false) == RX_BAD_LENGTH);
  CHECK(judge(paired, false, BRIDGE.data(), st, -1, false) == RX_BAD_LENGTH);
  CHECK(judge(paired, false, BRIDGE.data(), (const uint8_t*)"st\tx", 4, false) == RX_BAD_LENGTH);
  CHECK(judge(paired, false, BRIDGE.data(), nullptr, 2, false) == RX_BAD_LENGTH);
  const char* pr = "pair lb010203";
  CHECK(judge(loose, false, OTHER.data(), (const uint8_t*)pr, (int)strlen(pr), false) == RX_TAKE);
  CHECK(judge(loose, false, OTHER.data(), st, 2, false) == RX_NOT_BRIDGE);
  CHECK(judge(loose, false, (const uint8_t*)BCAST.data(), (const uint8_t*)pr, (int)strlen(pr), false) == RX_NOT_BRIDGE);
}

int main(int, char** argv) {
  std::string nf = std::string(argv[0]) + ".nvs"; NVS_FILE = nf.c_str();
  testRules();
  printf("  %s ident.h and judge() rules (%d checks)\n", bad ? "FAIL" : "ok  ", checks);
  failures += bad ? 1 : 0; total++; bad = checks = 0;

  // ---- today's bar, updated: nothing saved about pairing
  blank();
  boot("today's bar: paired by default, works as before", BAR, [] {
    run(500);
    CHECK(g_idWrites == 0 && g_sent.empty());                     // says nothing unasked, no hello
    radio(BRIDGE, "amb fire"); CHECK(sent("ack amb fire", &BRIDGE) == 1);
    radio(BRIDGE, "caps");     CHECK(sent("caps dev=bar v=1 leds=144 id=lbb2a828 alias=", &BRIDGE) == 1);
    radio(BRIDGE, "st");
    CHECK(sent("st amb=fire", &BRIDGE) == 1 && sent("st id=lbb2a828 alias=", &BRIDGE) == 1);
    CHECK(sent("st ") == 2);
    run(70000); CHECK(sent("hello") == 0);
  });
  boot("a track push and cue still work, with strangers talking over them", BAR, [] {
    run(500); clearLog();
    packet(YETI, "hello dev=jaw id=ss5fb428 alias=Yeti1 v=2");  // arrives first, before loop() runs
    packet(BRIDGE, "trk begin 7 2"); run(60);
    packet(OTHER, "stop");
    for (int i = 0; i < 28; i++) { packet(BRIDGE, "trk d " + std::to_string(i) + " AAAA"); run(30); }
    radio(BRIDGE, "trk end");
    CHECK(sent("ack trk begin") == 1 && sent("ack trk end") == 1 && sent("ack trk d") == 0);
    radio(BRIDGE, "cue 7 0 0"); CHECK(sent("ack cue 7 0 0") == 1);
    CHECK(sent("ack hello") == 0 && sent("ack stop") == 0);
    clearLog();
    radio(OTHER, "pair lbb2a828"); radio(OTHER, "unpair"); radio(OTHER, "st");
    CHECK(g_sent.empty() && g_idWrites == 0);
    CHECK(rxNotBridge == 5);
  });
  boot("bad packets from its own bridge are ignored whole", BAR, [] {
    run(500); clearLog();
    radio(BRIDGE, std::string(241, 'x')); radio(BRIDGE, "st\namb water"); radio(BRIDGE, std::string("st\0x", 4));
    radio(BRIDGE, "st\tx");
    CHECK(g_sent.empty() && rxBadLength == 4);
    radio(BRIDGE, std::string(240, 'x'));
    CHECK(sent("ack xxx") == 1 && g_sent[0].data.size() == 240);
  });
  boot("two replies in a row both go out, one at a time", BAR, [] {
    run(500); clearLog();
    packet(BRIDGE, "st"); run(2);
    CHECK(g_sent.size() == 1);                                    // the second waits for the first
    run(100);
    CHECK(g_sent.size() == 2 && g_sent[1].at - g_sent[0].at >= 25);
  });

  boot("a send with no report waits 150 ms before the next", BAR, [] {
    run(500); clearLog(); g_noCallback = true;
    packet(BRIDGE, "st"); run(100);  CHECK(g_sent.size() == 1);
    run(100);                        CHECK(g_sent.size() == 2);
  });
  blank();
  boot("unpair with a full queue: its reply still goes, and nothing queued before it", BAR, [] {
    run(500); clearLog(); g_noCallback = true;                    // the queue drains slowly
    for (int i = 0; i < 6; i++) { packet(BRIDGE, "st"); run(1); }
    packet(BRIDGE, "unpair"); run(1);
    g_noCallback = false; run(1000);
    CHECK(sent("unpaired lbb2a828", &BRIDGE) == 1);
    bool after = false, stAfter = false;                          // nothing to the bridge after it
    for (auto& x : g_sent) { if (after && x.to == key(BRIDGE.data())) stAfter = true;
                             if (x.data == "unpaired lbb2a828") after = true; }
    CHECK(!stAfter && sent("st ") <= 2);
  });

  // ---- unpair, and what survives
  blank();
  boot("pair from the default bridge is saved once; repeats write nothing", BAR, [] {
    run(500); clearLog();
    radio(BRIDGE, "pair lbb2a828"); CHECK(sent("paired lbb2a828", &BRIDGE) == 1 && g_idWrites == 1);
    radio(BRIDGE, "pair lbb2a828"); CHECK(sent("paired lbb2a828", &BRIDGE) == 2 && g_idWrites == 1);
    radio(BRIDGE, "pair lbf09e9eb2a828");
    CHECK(sent("paired lbf09e9eb2a828", &BRIDGE) == 1 && g_idWrites == 2);
    radio(BRIDGE, "pair ssb2a828"); CHECK(sent("pair err bad-id") == 1 && g_idWrites == 2);
    radio(BRIDGE, "pair");          CHECK(sent("pair err bad-id") == 2);
    radio(BRIDGE, "caps");          CHECK(sent("caps dev=bar v=1 leds=144 id=lbf09e9eb2a828 alias=") == 1);
  });
  boot("the switched ID survives a restart; back to the short one", BAR, [] {
    run(500); radio(BRIDGE, "caps"); CHECK(sent("caps dev=bar v=1 leds=144 id=lbf09e9eb2a828") == 1);
    radio(BRIDGE, "pair lbb2a828"); CHECK(sent("paired lbb2a828") == 1);
  });
  boot("unpair: saved, replies, then only hello", BAR, [] {
    run(500); clearLog();
    packet(BRIDGE, "unpair"); run(1);
    packet(BRIDGE, "st");                                         // during the goodbye: ignored
    run(400);
    CHECK(sent("unpaired lbb2a828", &BRIDGE) == 1 && sent("st ") == 0);
    CHECK(!g_peers.count(key(BRIDGE.data())));
    clearLog();
    radio(BRIDGE, "unpair"); radio(BRIDGE, "st"); run(3000);
    CHECK(sent("hello dev=bar id=lbb2a828 alias= v=2") == (int)g_sent.size());
    CHECK(g_sent.size() == 1 && g_sent[0].to == BCAST);
  });
  boot("unpair survives a restart: NOT the compiled-in bridge again", BAR, [] {
    run(5000);
    CHECK(sent("hello") == 1 && !g_peers.count(key(BRIDGE.data())));
    usb("forget"); CHECK(printed("forgot"));
  });
  boot("...and survives forget plus a restart", BAR, [] {
    run(5000); CHECK(sent("hello") == 1 && g_sent.size() == 1);
  });
  boot("an unpaired bar can be paired with another bridge", BAR, [] {
    run(100);
    radio(OTHER, "pair lbb2a828");
    CHECK(sent("paired lbb2a828", &OTHER) == 1);
    radio(BRIDGE, "st"); CHECK(sent("st ") == 0);
    radio(OTHER, "st");  CHECK(sent("st amb=", &OTHER) == 1);
  });
  boot("the new bridge survives a restart", BAR, [] {
    run(500); radio(OTHER, "caps"); radio(BRIDGE, "caps");
    CHECK(sent("caps", &OTHER) == 1 && sent("caps", &BRIDGE) == 0);
  });

  // ---- unpairing without a working bridge
  blank();
  boot("USB unpair works when the radio never reports back", BAR, [] {
    run(500); g_noCallback = true;
    Serial.in += "unpair\n"; run(1500);
    CHECK(printed("unpaired lbb2a828") && !g_peers.count(key(BRIDGE.data())));
    g_noCallback = false; run(5000); CHECK(sent("hello") >= 1);
  });

  blank();
  boot("unpair right after another reply still gets its own reply out", BAR, [] {
    run(500); clearLog();
    packet(BRIDGE, "amb fire"); run(3);                           // its ack starts the 25 ms gap
    packet(BRIDGE, "unpair"); run(400);
    CHECK(sent("unpaired lbb2a828", &BRIDGE) == 1);
  });

  // ---- a brand new bar
  blank();
  boot("nothing said before pairing is sent once paired", NEWB, [] {
    run(100);
    Serial.in += "caps\ncaps\ncaps\ncaps\n";                      // printed on USB, never queued
    packet(BRIDGE, "pair lb010203"); run(500);
    CHECK(sent("paired lb010203", &BRIDGE) == 1 && sent("caps") == 0);
  });
  blank();
  boot("new bar: hello only, at boot then every 30-35 s", NEWB, [] {
    run(100000);
    CHECK(sent("hello dev=bar id=lb010203 alias= v=2") == (int)g_sent.size());
    CHECK(g_sent.size() >= 3 && g_sent.size() <= 4 && g_sent[0].at < 5000);
    for (size_t i = 1; i < g_sent.size(); i++) {
      uint32_t gap = g_sent[i].at - g_sent[i - 1].at;
      CHECK(gap >= 30000 && gap <= 35001);
      CHECK(gap != 30000);                                        // the stub's random part is 2345
    }
    for (auto& s : g_sent) CHECK(s.to == BCAST);
    clearLog();
    usb("caps"); CHECK(g_sent.empty() && printed("caps dev=bar"));
    usb("pair lb010203"); CHECK(g_sent.empty() && printed("radio-only") && g_idWrites == 0);
    radio(OTHER, "amb water"); radio(OTHER, "pairx lb010203"); radio(OTHER, "pair lbb2a828");
    CHECK(g_sent.empty() && g_idWrites == 0);
  });
  boot("a pairing that cannot be saved is not a pairing", NEWB, [] {
    run(100); clearLog();
    g_nvsWriteFails = true; radio(BRIDGE, "pair lb010203");
    CHECK(sent("paired") == 0 && sent("pair err") == 0 && !g_peers.count(key(BRIDGE.data())));
    g_nvsWriteFails = false; g_addPeerFails = true; radio(BRIDGE, "pair lb010203");
    CHECK(sent("paired") == 0 && g_idWrites == 0);
    g_addPeerFails = false; run(40000); CHECK(sent("hello") >= 1);
    radio(BRIDGE, "pair lb010203"); CHECK(sent("paired lb010203", &BRIDGE) == 1);
    clearLog(); run(70000); CHECK(sent("hello") == 0);
    g_nvsWriteFails = true; radio(BRIDGE, "unpair");
    CHECK(sent("unpair err save", &BRIDGE) == 1);
    radio(BRIDGE, "amb fire"); CHECK(sent("ack amb fire", &BRIDGE) == 1);
  });

  // ---- damaged or foreign saved data never falls back to the compiled-in bridge
  boot("a pairing copied from another board is refused", BAR, [] {
    run(5000); CHECK(sent("hello dev=bar id=lbb2a828") == 1 && g_sent.size() == 1 && printed("unreadable"));
  });
  boot("a damaged pairing starts unpaired", BAR, [] { run(5000); CHECK(sent("hello") == 1 && g_sent.size() == 1); },
       [] { g_nvs["barid"]["pair"] = "junk"; });
  blank();
  boot("broken storage starts unpaired, not on the default", BAR, [] {
    run(5000); CHECK(sent("hello") == 1 && g_sent.size() == 1);
  }, [] { g_nvsBroken = true; });

  // ---- alias, forget, line lengths
  blank();
  boot("alias: set, encoded, refused when bad; forget keeps it", BAR, [] {
    run(500); clearLog();
    radio(BRIDGE, "alias Tiki Fire"); CHECK(sent("ok alias=Tiki%20Fire") == 1 && g_idWrites == 1);
    radio(BRIDGE, "alias Tiki Fire"); radio(BRIDGE, "alias");
    CHECK(sent("ok alias=Tiki%20Fire") == 3 && g_idWrites == 1);
    radio(BRIDGE, "alias " + std::string(33, 'x')); CHECK(sent("alias err") == 1 && g_idWrites == 1);
    radio(BRIDGE, "save"); radio(BRIDGE, "pair lbb2a828");
    radio(BRIDGE, "forget"); CHECK(sent("forgot") == 1);
    radio(BRIDGE, "amb fire"); CHECK(sent("ack amb fire", &BRIDGE) == 1);
  });
  boot("...and the alias and pairing are still there after a restart", BAR, [] {
    run(500); radio(BRIDGE, "caps");
    CHECK(sent("caps dev=bar v=1 leds=144 id=lbb2a828 alias=Tiki%20Fire", &BRIDGE) == 1 && !printed("compiled in"));
    usb("show"); CHECK(g_peers.count(key(BRIDGE.data())) == 1);
  });
  boot("the longest replies fit in 240 bytes without being cut", BAR, [] {
    run(500);
    radio(BRIDGE, "pair lbf09e9eb2a828");
    radio(BRIDGE, "alias " + std::string(8, '=') + " " + std::string(22, '>') + "=");   // 32 bytes, 96 encoded
    clearLog();
    radio(BRIDGE, "st", 1000); radio(BRIDGE, "caps", 1000);
    CHECK(sent("st amb=") == 1 && sent("st id=lbf09e9eb2a828 alias=%3D") == 1 && sent("caps") == 1);
    CHECK(!printed("cut short"));
  });

  blank();
  printf("%d of %d groups passed\n", total - failures, total);
  return failures ? 1 : 0;
}
