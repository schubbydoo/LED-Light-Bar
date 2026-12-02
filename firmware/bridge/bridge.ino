/*
  The bridge — the SFX Box's radio.

  A XIAO ESP32C3 on the Pi's USB that turns serial lines into ESP-NOW packets
  and back. The Pi 4 cannot transmit ESP-NOW on its own radio: the protocol
  rides 802.11 vendor-specific action frames and needs monitor mode with packet
  injection, which the onboard CYW43455 does not do. Hence a co-processor.

  ESP-NOW rather than WiFi, and the distinction is the whole reason:
  it uses the 2.4 GHz radio and *nothing else from the stack* — no access point,
  no SSID, no association, no DHCP, no router. Two ESP32s address each other by
  MAC. The link comes up when both ends have power and stays up with every
  router in the building switched off. The tiki already runs its eyes on 433 MHz
  relays and needs no network; putting the light bar on WiFi would make the whole
  prop depend on infrastructure it currently does without.

  ---------------------------------------------------------------------------
  IT FORWARDS TEXT, VERBATIM

  Anything typed at this board's serial port goes out as-is, and the bar feeds it
  into the SAME command parser it already uses for its own serial port. So every
  command the bar understands worked over the radio the moment this existed —
  `amb water`, `set yellow 0.9`, `speak 4` — with no protocol to keep in step.

  That is worth more than a compact binary format at this stage. The wire is
  human-readable, so a mismatch between the two ends is *visible* rather than a
  silently misaligned struct, and the link can be exercised by hand before
  anything on the Pi knows it exists. Control traffic is a handful of small
  packets per show; there is nothing to optimise.

  The one thing that will NOT be text is the envelope track, which is bulk data
  pushed at provisioning time. That earns a binary message type when it lands.

  ---------------------------------------------------------------------------
  MORE THAN ONE PROP

  A line is for the light bar unless it says otherwise:

      amb water            -> the bar          (unchanged: nothing needs to change)
      @bar amb water       -> the bar, said explicitly
      @jaw cue 12 0 40     -> the jaw prop

  The prefix is stripped; the prop never sees it, so every prop understands the
  same command language and a new prop needs no change to the protocol.

  Replies come back tagged by who sent them. The bar's are exactly what they
  always were (`bar> ...` and `-> ok`); any other prop gets its name on them
  (`jaw> ...`, `-> ok @jaw`) so two props talking at once cannot be confused.

  PACING IS PER PROP AND DOES NOT BLOCK. This used to sleep 60 ms after every
  line, which stalled the whole bridge — with two props, a cue for one would
  wait behind a position update for the other, in a system whose sync is
  measured in tens of milliseconds. Now each prop has its own gap, and a line
  for one prop can go out while another is inside its gap. The gap itself is
  UNCHANGED at 60 ms, because that is what the bar was proven against and
  nobody has measured less. `.gap <ms>` tunes it live for normal lines; `trk`
  lines always keep 60. The logic is in bridge_logic.h and is tested without a
  board by test/run.sh.

  ---------------------------------------------------------------------------
  ADDING AND DROPPING PROPS   (docs/09-bridge-peers-review.md)

      .ver                    -> bridge v=3 peers=2/16 line=240
      .peer add <id> <mac>    add a prop, or RENAME the one with that MAC
      .peer drop <id>         its queued lines are deleted too
      .peer list              one `-> peer <id> <mac>` each, then `-> peers end n=<n>`

  Answers are `-> peer ok ...` or `-> peer err <reason> ...`. The list is kept in
  flash and written only when it changes.

  THE BAR IS ALWAYS ENTRY 0, so it is always the FIRST line of `.peer list`. Its MAC
  is compiled in. Since v3 it can be renamed like any board (`.peer add lbb2a828
  <its MAC>`, and `.peer add bar <its MAC>` undoes that), but it cannot be dropped.
  A line with no `@` still goes to entry 0, whatever it is called, so a box that
  has not moved to IDs keeps working.

  A board that is not on the list is never shown as the bar, and its text is never
  printed, except a checked hello:

      new> <mac> hello dev=jaw id=<ss id> alias=<alias> v=2
      new> <mac> hello dev=bar id=<lb id> alias=<alias> v=2
      new> <mac> other                    something else was heard from it

  Both are limited, so a noisy board cannot flood the port. `.peer add` only lets
  the bridge talk to a board. The board decides whom it obeys: that is `pair`, an
  ordinary line sent to it. Neither is security, because a MAC can be faked.

  A line from the host with a control character inside it is refused. Control
  characters in what a prop says are replaced with `?`.

  ---------------------------------------------------------------------------
  THE PART THAT IS NOT NEGOTIABLE

  Both ends must be on the same WiFi channel. Neither is associated with an
  access point, so nothing negotiates it for them — it is set explicitly at both
  ends and must match. A channel mismatch does not error: `esp_now_send` returns
  ESP_OK and the delivery callback reports failure, which reads as "the other
  board is off" and sends you looking at power.
*/

#include <WiFi.h>
#include <esp_now.h>
#include <esp_wifi.h>
#include <Preferences.h>
#include "bridge_logic.h"

// ---------------------------------------------------------------------------
// The props this bridge can talk to. Entry 0 is the light bar and is the DEFAULT:
// a line with no `@name` goes there, which is what keeps everything written
// before a second prop existed working untouched. Its MAC is compiled in. See
// firmware/README.md — that table is the authority for MACs.
//
// The rest are added and dropped at runtime (`.peer`) and kept in flash. Only
// loop() and setup() touch this table; the radio callbacks never do.
static const uint8_t BAR_MAC[6] = {0xF0, 0x9E, 0x9E, 0xB2, 0xA8, 0x28};

static bridge::Peer peers[bridge::MAX_PEERS];
static const char*  PEER_NAMES[bridge::MAX_PEERS];   // points into `peers`, for route()
static bool         radioOk[bridge::MAX_PEERS];      // registered with ESP-NOW
static uint8_t      ownMac[6];

// Fixed, and identical on every prop. Nothing negotiates this for us.
static const uint8_t LINK_CHANNEL = 1;

// ---------------------------------------------------------------------------
// State. One send is in flight at a time, ever — see bridge_logic.h for why.

static bridge::Queue  queue;
static uint32_t       nextAllowed[bridge::MAX_PEERS];   // end of each prop's gap
static uint32_t       gapMs = bridge::GAP_DEFAULT_MS;   // `.gap` changes this

static bool           inFlight = false;
static int            flightPeer = 0;
static char           flightText[bridge::MAX_LINE + 1];
static uint32_t       flightSince = 0;
static const uint32_t FLIGHT_TIMEOUT_MS = 200;   // the callback normally lands in a few

// A send whose report never came OWES us one. If it turned up during the next send
// to the same prop, it would be taken for that send's result. So that prop waits
// for it, and if it still has not come, ESP-NOW is restarted to clear it. The
// other props carry on: reports are matched by MAC.
static bool           owed[bridge::MAX_PEERS];
static uint32_t       owedSince[bridge::MAX_PEERS];
static const uint32_t OWED_WAIT_MS = 300;

static bool           radioUp = false;
static uint32_t       radioTriedAt = 0;
static const uint32_t RADIO_RETRY_MS = 2000;

static uint32_t sentOk[bridge::MAX_PEERS], sentFail[bridge::MAX_PEERS];
static uint32_t usbDropped = 0, lateReports = 0, strayReports = 0, radioRestarts = 0;
static uint32_t unknownHidden = 0;

// Unknown boards: how often each kind of line may be printed. See Limiter.
static bridge::Limiter helloLimit(10000, 10000, 8);
static bridge::Limiter otherLimit(30000, 10000, 4);

// ---------------------------------------------------------------------------
// Output. Every line is ONE write, and only loop() and setup() print, so two lines
// can never be mixed together.
//
// With the timeout at 0 and a host connected, the core queues a write that fits
// its buffer whole or not at all, and says which. So a line is lost whole, and
// counted, never cut in half. Do NOT check availableForWrite() first and skip the
// write: write() is also what restarts stalled output, so skipping it could
// silence the bridge for good.

static bool tryEmit(bridge::Line& l) {
  l.buf[l.n]     = '\r';               // Line always leaves room for these two
  l.buf[l.n + 1] = '\n';
  size_t len = (size_t)l.n + 2;
  return Serial.write((const uint8_t*)l.buf, len) == len;
}

static void emit(bridge::Line& l) { if (!tryEmit(l)) usbDropped++; }

static void say(const char* text) { bridge::Line l; l.s(text); emit(l); }

// " @name" for every prop but the bar while it is still called `bar`, whose replies
// stay exactly as they have always been: the SFX Box may be matching on "-> ok".
// Once the bar is renamed to its ID (v3), it is tagged like any board.
static void addTag(bridge::Line& l, int peer) {
  if (peer != 0 || strcmp(peers[0].name, "bar")) l.s(" @").s(peers[peer].name);
}

// ---------------------------------------------------------------------------
// The saved list.

static Preferences prefs;
static const char* PREFS_NS  = "bridge";
static const char* PREFS_KEY = "peers";
static bool        listSaved = false;       // flash holds exactly what is in `peers`
static bool        listUnreadable = false;

static bool savePeers() {
  bridge::SavedPeers s;
  memset(&s, 0, sizeof s);
  s.version = bridge::SAVED_VERSION;
  memcpy(s.peer, peers, sizeof peers);
  if (!prefs.begin(PREFS_NS, false)) return false;
  bool ok = prefs.putBytes(PREFS_KEY, &s, sizeof s) == sizeof s;
  prefs.end();
  return ok;
}

// The bar and the Yeti (as `jaw`) are the starting list, saved ONCE. After that the
// saved list is used as it is, so a dropped `jaw` stays dropped. A list that
// cannot be read is not overwritten until something changes it.
static void restorePeers() {
  memset(peers, 0, sizeof peers);
  bridge::setPeer(peers[0], "bar", BAR_MAC);
  bridge::setPeer(peers[1], "jaw", bridge::YETI_MAC);
  for (int i = 0; i < bridge::MAX_PEERS; i++) PEER_NAMES[i] = peers[i].name;

  bool never = false, got = false;
  bridge::SavedPeers s;
  memset(&s, 0, sizeof s);
  // Opened for WRITING, which creates the namespace on the first boot. So a failure
  // here means the storage is broken, not that nothing was ever saved.
  if (prefs.begin(PREFS_NS, false)) {
    never = !prefs.isKey(PREFS_KEY);
    got = !never && prefs.getBytesLength(PREFS_KEY) == sizeof s
          && prefs.getBytes(PREFS_KEY, &s, sizeof s) == sizeof s;
    prefs.end();
  }
  bool loaded = got && bridge::loadPeers(s, BAR_MAC, peers);
  listUnreadable = !never && !loaded;
  listSaved = loaded || (never && savePeers());
}

// ---------------------------------------------------------------------------
// The radio callbacks. They run in the WiFi task, so each one copies what it was
// given and leaves. Both queues are shared with loop() under `radioMux`.

static portMUX_TYPE radioMux = portMUX_INITIALIZER_UNLOCKED;

static const int        RX_SLOTS = 16;
static bridge::RxPacket rxq[RX_SLOTS];
static int              rxHead = 0, rxCount = 0;
static uint32_t         rxLost = 0, rxTooLong = 0;

static const int        RESULT_SLOTS = 8;
static bridge::TxResult results[RESULT_SLOTS];
static int              resultHead = 0, resultCount = 0;

// New-style callbacks. This core (esp32 3.3.x / IDF 5.5) passes an info struct
// rather than a bare MAC, and the two-argument `(const uint8_t*, status)` form
// every tutorial still shows does not compile against it.
static void onSent(const esp_now_send_info_t* info, esp_now_send_status_t status) {
  if (!info || !info->des_addr) return;
  portENTER_CRITICAL(&radioMux);
  if (resultCount < RESULT_SLOTS) {
    bridge::TxResult& r = results[(resultHead + resultCount) % RESULT_SLOTS];
    memcpy(r.mac, info->des_addr, 6);        // only valid inside this callback
    r.ok = (status == ESP_NOW_SEND_SUCCESS);
    resultCount++;
  }
  portEXIT_CRITICAL(&radioMux);
}

static void onRecv(const esp_now_recv_info_t* info, const uint8_t* data, int len) {
  if (!info || !info->src_addr || len <= 0) return;
  portENTER_CRITICAL(&radioMux);
  if (len > bridge::RX_MAX)       rxTooLong++;
  else if (rxCount >= RX_SLOTS)   rxLost++;
  else {
    bridge::RxPacket& p = rxq[(rxHead + rxCount) % RX_SLOTS];
    memcpy(p.mac, info->src_addr, 6);
    memcpy(p.data, data, len);
    p.len = len;
    rxCount++;
  }
  portEXIT_CRITICAL(&radioMux);
}

static bool takePacket(bridge::RxPacket& out) {
  bool got = false;
  portENTER_CRITICAL(&radioMux);
  if (rxCount) {
    out = rxq[rxHead];
    rxHead = (rxHead + 1) % RX_SLOTS;
    rxCount--;
    got = true;
  }
  portEXIT_CRITICAL(&radioMux);
  return got;
}

static bool takeResult(bridge::TxResult& out) {
  bool got = false;
  portENTER_CRITICAL(&radioMux);
  if (resultCount) {
    out = results[resultHead];
    resultHead = (resultHead + 1) % RESULT_SLOTS;
    resultCount--;
    got = true;
  }
  portEXIT_CRITICAL(&radioMux);
  return got;
}

// ---------------------------------------------------------------------------
// What the props say. A prop's words come out tagged by who sent them, so they
// cannot be mistaken for something this board said, or for another prop. The
// bar's tag is exactly what it has always been.

static void printPacket(const bridge::RxPacket& p) {
  int who = bridge::findMac(peers, p.mac);
  if (who >= 0) {
    bridge::Line l;
    l.s(peers[who].name).s("> ").clean(p.data, p.len);
    emit(l);
    return;
  }
  // Not one of ours. A checked `hello` is passed on with the MAC it came from;
  // of anything else, only that something was heard. See helloOk().
  bool hello = bridge::helloOk(p.data, p.len, p.mac);
  if (!(hello ? helloLimit : otherLimit).allow(p.mac, millis())) { unknownHidden++; return; }
  bridge::Line l;
  l.s("new> ").mac(p.mac).c(' ');
  if (hello) l.clean(p.data, p.len);
  else       l.s("other");
  emit(l);
}

static void serviceReceiving() {
  static bridge::RxPacket p;                 // 260 bytes: off the stack
  for (int i = 0; i < RX_SLOTS && takePacket(p); i++) printPacket(p);
}

// ---------------------------------------------------------------------------
// The radio itself.

static bool addRadioPeer(const uint8_t* mac) {
  if (esp_now_is_peer_exist(mac)) return true;
  esp_now_peer_info_t peer = {};
  memcpy(peer.peer_addr, mac, 6);
  peer.channel = LINK_CHANNEL;               // 0 would mean "whatever channel we are on"
  peer.encrypt = false;                      // pairing prevents mistakes; it is not security
  return esp_now_add_peer(&peer) == ESP_OK;
}

static bool dropRadioPeer(const uint8_t* mac) {
  return !esp_now_is_peer_exist(mac) || esp_now_del_peer(mac) == ESP_OK;
}

static bool startRadio() {
  radioTriedAt = millis();
  memset(radioOk, 0, sizeof radioOk);
  radioUp = esp_now_init() == ESP_OK;
  if (!radioUp) return false;
  esp_now_register_send_cb(onSent);
  esp_now_register_recv_cb(onRecv);
  for (int i = 0; i < bridge::MAX_PEERS; i++) {
    if (!peers[i].name[0]) continue;
    radioOk[i] = addRadioPeer(peers[i].mac);
    if (!radioOk[i]) { bridge::Line l; l.s("could not add peer ").s(peers[i].name); emit(l); }
  }
  return true;
}

// Never with a send in flight: its report would be lost.
static void restartRadio() {
  radioRestarts++;
  esp_now_deinit();
  portENTER_CRITICAL(&radioMux);
  resultCount = 0;
  portEXIT_CRITICAL(&radioMux);
  memset(owed, 0, sizeof owed);
  say(startRadio() ? "-> ESP-NOW restarted" : "-> ESP-NOW RESTART FAILED — nothing will send; retrying");
}

// ---------------------------------------------------------------------------
// Sending. loop() calls this every pass; it never waits.

static void finishFlight(bool ok, bool noCallback) {
  uint32_t now = millis();
  int p = flightPeer;
  bridge::Line l;
  if (ok) {
    sentOk[p]++;
    l.s("-> ok");
    addTag(l, p);
  } else {
    sentFail[p]++;
    if (noCallback) {
      l.s("-> NO SEND CALLBACK — radio did not report; treating as failed");
      addTag(l, p);
      owed[p] = true;
      owedSince[p] = now;
    } else {
      l.s("-> DELIVERY FAILED");
      addTag(l, p);
      l.s(" — prop off, out of range, or on another channel");
    }
  }
  emit(l);
  // The gap runs from when the send COMPLETED, not from when it was queued.
  nextAllowed[p] = now + bridge::gapAfter(flightText, gapMs);
  inFlight = false;
}

static void takeResults() {
  bridge::TxResult r;
  while (takeResult(r)) {
    if (inFlight && bridge::sameMac(r.mac, peers[flightPeer].mac)) { finishFlight(r.ok, false); continue; }
    int p = bridge::findMac(peers, r.mac);
    if (p >= 0 && owed[p]) { owed[p] = false; lateReports++; }
    else strayReports++;
  }
}

static void serviceSending() {
  takeResults();
  uint32_t now = millis();

  // A gap that has ended is moved up to now. Left alone, it would look like it was
  // in the future once a prop had been quiet for about 25 days.
  for (int i = 0; i < bridge::MAX_PEERS; i++)
    if (bridge::reached(now, nextAllowed[i])) nextAllowed[i] = now;

  if (inFlight) {
    if (now - flightSince <= FLIGHT_TIMEOUT_MS) return;   // still on its way
    finishFlight(false, true);
  }

  bool restart = !radioUp && now - radioTriedAt >= RADIO_RETRY_MS;
  for (int i = 0; i < bridge::MAX_PEERS; i++)
    if (owed[i] && now - owedSince[i] >= OWED_WAIT_MS) restart = true;
  if (restart) restartRadio();

  int i = queue.pick(now, nextAllowed, owed);
  if (i < 0) return;

  static bridge::Slot s;
  queue.take(i, s);
  flightPeer = s.peer;
  strcpy(flightText, s.text);

  esp_err_t e = esp_now_send(peers[s.peer].mac, (const uint8_t*)s.text, s.len);
  if (e != ESP_OK) {
    sentFail[s.peer]++;
    bridge::Line l;
    l.s("-> send refused");
    addTag(l, s.peer);
    l.s(" (peer not added?)");
    emit(l);
    nextAllowed[s.peer] = millis() + bridge::gapAfter(s.text, gapMs);
    return;
  }
  // The report may already be in. It waits in `results` until the next pass.
  inFlight = true;
  flightSince = millis();
}

// ---------------------------------------------------------------------------
// `.peer`. A change counts only once it works on the radio AND is saved. If
// either fails, the bridge goes back to what it was.

static void peerError(const char* why, const char* id) {
  bridge::Line l;
  l.s("-> peer err ").s(why);
  if (*id) l.c(' ').s(id);
  emit(l);
}

static void peerDone(const char* what, int slot, const char* id) {
  bridge::Line l;
  l.s("-> peer ok ").s(what).c(' ').s(id);
  if (slot >= 0) l.c(' ').mac(peers[slot].mac);
  emit(l);
}

// A report for this prop may still be on its way.
static bool peerBusy(int i) { return owed[i] || (inFlight && flightPeer == i); }

static void clearSlotState(int i) {
  nextAllowed[i] = millis();
  sentOk[i] = sentFail[i] = 0;
  owed[i] = false;
}

static void peerAdd(const char* id, const char* macText) {
  uint8_t mac[6];
  bridge::AddPlan plan = bridge::planAdd(peers, id, macText, ownMac, mac);
  if (plan.err) { peerError(plan.err, id); return; }
  int i = plan.slot;

  if (plan.kind == bridge::ADD_RENAME && peerBusy(i)) { peerError("busy", id); return; }

  // Repeating an add also mends whatever had failed before.
  if (!radioOk[i] && !(radioUp && addRadioPeer(mac))) { peerError("radio", id); return; }
  radioOk[i] = true;

  if (plan.kind != bridge::ADD_SAME || !listSaved) {
    bridge::Peer before = peers[i];
    if (plan.kind == bridge::ADD_NEW) clearSlotState(i);
    bridge::setPeer(peers[i], id, mac);
    if (!savePeers()) {
      peers[i] = before;
      // Cleared even if the radio keeps it: this entry is empty again, and the next
      // prop to use it must be registered itself.
      if (plan.kind == bridge::ADD_NEW) { dropRadioPeer(mac); radioOk[i] = false; }
      peerError("save", id);
      return;
    }
    listSaved = true;
    listUnreadable = false;
  }
  peerDone("add", i, id);
}

static void peerDrop(const char* id) {
  int i = bridge::findName(peers, id);
  if (i < 0)       { peerError("unknown", id); return; }
  if (i == 0)      { peerError("reserved", id); return; }   // the bar compiled into this bridge
  if (peerBusy(i)) { peerError("busy", id); return; }

  bridge::Peer before = peers[i];
  bool wasOnRadio = radioOk[i];
  if (radioUp && !dropRadioPeer(before.mac)) { peerError("radio", id); return; }
  radioOk[i] = false;
  memset(&peers[i], 0, sizeof peers[i]);
  if (!savePeers()) {
    peers[i] = before;
    if (wasOnRadio) radioOk[i] = addRadioPeer(before.mac);
    peerError("save", id);
    return;
  }
  listSaved = true;
  listUnreadable = false;

  // Before this entry can be used again: a line left here would go to whichever
  // prop took its place.
  int gone = queue.purge(i);
  clearSlotState(i);
  if (gone) {
    bridge::Line l;
    l.s("-> ").u((uint32_t)gone).s(" queued line(s) deleted @").s(id);
    emit(l);
  }
  peerDone("drop", -1, id);
}

// `.peer list` goes out as fast as the host takes it. No further input is read
// until it ends, so the table cannot change half way through. If the host stops
// reading, it gives up: without its `end` line, the list is incomplete.
static int            listAt = -1;                  // -1: no list in progress
static uint32_t       listSince = 0;
static const uint32_t LIST_GIVE_UP_MS = 500;

static void serviceList() {
  while (listAt >= 0) {
    bridge::Line l;
    if (listAt < bridge::MAX_PEERS) {
      if (!peers[listAt].name[0]) { listAt++; continue; }
      l.s("-> peer ").s(peers[listAt].name).c(' ').mac(peers[listAt].mac);
    } else {
      l.s("-> peers end n=").u((uint32_t)bridge::countPeers(peers));
    }
    if (!tryEmit(l)) {
      if (millis() - listSince >= LIST_GIVE_UP_MS) { usbDropped++; listAt = -1; }
      return;
    }
    listSince = millis();
    listAt = (listAt < bridge::MAX_PEERS) ? listAt + 1 : -1;
  }
}

// `rest` is what follows ".peer". It is cut into words in place.
static void peerCommand(char* rest) {
  char* word[4];
  int n = 0;
  for (char* p = rest; *p && n < 4; ) {
    while (bridge::isBlank(*p)) *p++ = 0;
    if (!*p) break;
    word[n++] = p;
    while (*p && !bridge::isBlank(*p)) p++;
  }
  if      (n == 3 && !strcmp(word[0], "add"))  peerAdd(word[1], word[2]);
  else if (n == 2 && !strcmp(word[0], "drop")) peerDrop(word[1]);
  else if (n == 1 && !strcmp(word[0], "list")) { listAt = 0; listSince = millis(); serviceList(); }
  else say("-> peer err usage: .peer add <id> <mac> | .peer drop <id> | .peer list");
}

// ---------------------------------------------------------------------------
// One complete line from the host.

static void printPeerTable() {
  for (int i = 0; i < bridge::MAX_PEERS; i++) {
    if (!peers[i].name[0]) continue;
    bridge::Line l;
    l.s(i == 0 ? "  * " : "    ");                   // * marks the default
    l.s(peers[i].name).s("  ").mac(peers[i].mac);
    emit(l);
  }
}

static void printStats() {
  // The first line and the per-prop lines keep their old format, in case
  // something reads them.
  uint32_t ok = 0, fail = 0;
  for (int i = 0; i < bridge::MAX_PEERS; i++) { ok += sentOk[i]; fail += sentFail[i]; }
  { bridge::Line l; l.s("sent ok ").u(ok).s("  failed ").u(fail); emit(l); }
  for (int i = 0; i < bridge::MAX_PEERS; i++) {
    if (!peers[i].name[0]) continue;
    bridge::Line l;
    l.s("  ").s(peers[i].name).s(" ok ").u(sentOk[i]).s("  failed ").u(sentFail[i]);
    emit(l);
  }
  portENTER_CRITICAL(&radioMux);
  uint32_t lost = rxLost, tooLong = rxTooLong;
  portEXIT_CRITICAL(&radioMux);
  { bridge::Line l; l.s("received: lost ").u(lost).s("  too long ").u(tooLong)
                     .s("  unknown not shown ").u(unknownHidden); emit(l); }
  { bridge::Line l; l.s("usb lines lost ").u(usbDropped).s("  late reports ").u(lateReports)
                     .s("  stray reports ").u(strayReports)
                     .s("  radio restarts ").u(radioRestarts); emit(l); }
  say(listSaved ? "peer list: saved"
                : listUnreadable ? "peer list: saved one UNREADABLE, using bar and jaw"
                                 : "peer list: NOT SAVED");
}

static void gapCommand(const char* line) {
  // `.gap` reports; `.gap 30` sets. Never touches bulk pacing.
  bridge::Line l;
  if (line[4] == ' ' && line[5]) {
    long v = atol(line + 5);
    if (v < 0 || v > 1000) { say("-> gap must be 0..1000 ms"); return; }
    gapMs = (uint32_t)v;
    l.s("-> ");
  }
  l.s("gap ").u(gapMs).s(" ms (trk lines stay at 60)");
  emit(l);
}

static void bridgeCommand(char* line) {
  if (!strcmp(line, ".stats")) {
    printStats();
  } else if (!strcmp(line, ".mac")) {
    bridge::Line l; l.mac(ownMac); emit(l);
  } else if (!strcmp(line, ".peers")) {
    printPeerTable();
  } else if (!strcmp(line, ".ver")) {
    bridge::Line l;
    l.s("-> bridge v=3 peers=").u((uint32_t)bridge::countPeers(peers)).c('/').u(bridge::MAX_PEERS)
     .s(" line=").u(bridge::MAX_LINE);
    emit(l);
  } else if (!strncmp(line, ".peer", 5) && (!line[5] || bridge::isBlank(line[5]))) {
    peerCommand(line + 5);
  } else if (!strncmp(line, ".gap", 4)) {
    gapCommand(line);
  } else {
    say("-> unknown bridge command. Known: .stats .mac .peers .gap .ver .peer");
  }
}

static bridge::RouteResult routeLine(const char* line, int& peer, const char*& payload,
                                     const char*& badName, int& badLen) {
  return bridge::route(line, PEER_NAMES, bridge::MAX_PEERS, peer, payload, badName, badLen);
}

// For a line refused before it was routed: says why, and which prop it was for.
static void refuse(const char* why, char* line) {
  bridge::trim(line);
  int peer; const char* payload; const char* badName; int badLen;
  routeLine(line, peer, payload, badName, badLen);      // leaves peer 0 if it cannot tell
  bridge::Line l;
  l.s(why);
  addTag(l, peer);
  emit(l);
}

static void handleLine(char* line) {
  bridge::trim(line);
  if (!*line) return;

  // Commands for the bridge itself are prefixed with a dot, so they cannot
  // collide with anything a prop might ever understand.
  if (line[0] == '.') { bridgeCommand(line); return; }

  int peer;
  const char* payload;
  const char* badName; int badLen;
  bridge::RouteResult r = routeLine(line, peer, payload, badName, badLen);
  if (r == bridge::ROUTE_UNKNOWN_PEER) {
    bridge::Line l;
    l.s("-> unknown prop @").clean(badName, badLen > 32 ? 32 : badLen).s(" — known:");
    for (int i = 0; i < bridge::MAX_PEERS; i++)
      if (peers[i].name[0]) l.c(' ').s(peers[i].name);
    emit(l);
    return;
  }
  if (r == bridge::ROUTE_EMPTY) {
    say("-> nothing to send after the @name");
    return;
  }
  // Refuse, loudly. The old code clipped an over-long line at 240 characters and
  // sent the stump — a track chunk arriving 8 characters short corrupted the
  // track without any error. A line that cannot be sent whole is not sent.
  if (strlen(payload) > (size_t)bridge::MAX_LINE) {
    bridge::Line l;
    l.s("-> line too long (").u((uint32_t)strlen(payload)).s(" > ").u(bridge::MAX_LINE)
     .s("), not sent — split it at the sender");
    addTag(l, peer);
    emit(l);
    return;
  }
  if (!queue.push(peer, payload)) {
    bridge::Line l;
    l.s("-> bridge queue full, line dropped");
    addTag(l, peer);
    emit(l);
    return;
  }
  // The reply ("-> ok" / "-> DELIVERY FAILED") is printed when the radio reports
  // back, from serviceSending(). It is no longer printed before this returns.
}

// Collect lines without ever waiting for the rest of one.
static void serviceInput() {
  // "@name " in front of a full-size payload must fit: 1 + 15 + 1 + 240 is 257.
  static char buf[bridge::MAX_LINE + 64];
  static int  len = 0;
  static bool overflow = false;

  while (listAt < 0 && Serial.available()) {
    char c = (char)Serial.read();
    if (c != '\n' && c != '\r') {
      // A line that does not fit is not clipped and sent: it is refused whole.
      if (len < (int)sizeof(buf) - 1) buf[len++] = c;
      else overflow = true;
      continue;
    }
    buf[len] = 0;
    int n = len;
    bool tooLong = overflow;
    len = 0;
    overflow = false;
    if (tooLong)                         refuse("-> line too long, not sent — split it at the sender", buf);
    else if (!bridge::hostLineOk(buf, n)) refuse("-> control character in line, not sent", buf);
    else if (n)                          handleLine(buf);
  }
}

// ---------------------------------------------------------------------------

void setup() {
  // 80 MHz, not the default 160. This board only shuttles text between serial
  // and the radio; it was running warm for no benefit. The radio is unaffected
  // (TX power and channel are untouched), so link range does not change.
  setCpuFrequencyMhz(80);
  // Both are 256 bytes by default. Output: a full peer list is more than that, and
  // a line that does not fit is lost. Input: saving the list pauses loop() for a
  // moment, and the host may be sending meanwhile. Must come before begin().
  Serial.setTxBufferSize(4096);
  Serial.setRxBufferSize(1024);
  Serial.begin(115200);
  // NEVER BLOCK ON A PORT NOBODY IS READING.
  //
  // This is USB CDC, not a UART. If no host has the endpoint open, the TX
  // buffer fills and Serial.println() waits for a reader that will never come —
  // so the sketch stalls, stops servicing the radio, and looks like a link
  // fault. It cost a long diagnosis: every track push SUCCEEDED while a serial
  // monitor was open and FAILED without one, because the monitor was draining
  // the buffer. A prop in a tiki has nothing attached.
  Serial.setTxTimeoutMs(0);
  uint32_t t0 = millis();
  while (!Serial && millis() - t0 < 1500) { delay(10); }

  restorePeers();

  WiFi.mode(WIFI_STA);
  WiFi.disconnect();                 // never associate; we only want the radio
  esp_wifi_set_channel(LINK_CHANNEL, WIFI_SECOND_CHAN_NONE);
  WiFi.macAddress(ownMac);
  for (int i = 0; i < bridge::MAX_PEERS; i++) nextAllowed[i] = millis();

  say("");
  say("=== SFX Box bridge — serial <-> ESP-NOW ==================");
  { bridge::Line l; l.s("my MAC   : ").mac(ownMac); emit(l); }
  { bridge::Line l; l.s("channel  : ").u(LINK_CHANNEL); emit(l); }
  say("props    : (* = default, gets lines with no @name)");
  printPeerTable();
  if (!listSaved) say(listUnreadable ? "saved list UNREADABLE — using bar and jaw"
                                     : "could not save the list — using bar and jaw");

  if (!startRadio()) say("ESP-NOW INIT FAILED — nothing will send. Retrying.");

  say("ready. Anything you type goes to the bar; '@name ...' goes to that prop.");
  say("  try:  amb water   |   set yellow 0.9   |   speak 4");
  say("  '.stats' counts   '.peers' the table   '.gap' pacing   '.peer' add/drop/list   '.ver'");
  say("==========================================================");
}

void loop() {
  serviceList();
  serviceInput();
  serviceReceiving();
  serviceSending();

  // Yield between polls. Without this loop() spins flat out: the Arduino core's
  // loop task outranks the idle task, so the CPU never idles and the board runs
  // warm around the clock. 1 ms costs nothing now that nothing waits on it.
  delay(1);
}
