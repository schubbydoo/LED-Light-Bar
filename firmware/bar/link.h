/*
  The light bar's radio link: which bridge it obeys, its ID and alias, and the
  queue its replies go out through. Kept out of bar.ino so test/run.sh can run
  this exact code on a PC against the stubs in test/stubs, without FastLED.

  It follows the servo board's rules (its firmware/jaw/jaw.ino and ident.h, and
  docs/10-light-bar-id.md here). Where this reads like jaw.ino, that is on purpose:
  the two boards must behave the same on the radio.

  ---------------------------------------------------------------------------
  WHICH BOARD THIS IS, AND WHICH BRIDGE IT OBEYS

  The ID is `lb` + the last 3 bytes of the station MAC (lbb2a828), or the full MAC
  if the box says so. It never changes by itself. The alias is a name people can
  change.

    pair <id>      RADIO ONLY. Obey the bridge that sent this, under this ID (this
                   bar's short or full one). Saved, then `paired <id>`. The same
                   bridge may repeat it, or switch between the two IDs. A paired bar
                   never hears any other bridge.
    unpair         from its own bridge, or over USB. Saved, then `unpaired <id>`, and
                   once that has gone out (or 1 s has passed) it stops using the bridge.
    alias [text]   set the name, up to 32 bytes, saved at once -> `ok alias=<encoded>`.
                   Without text, it reports the name.

  A PAIRED bar reads only its own bridge's packets. An UNPAIRED one reads only
  `pair <id>`, and sends only a broadcast, soon after boot and then every 30-35 s:

      hello dev=bar id=<id> alias=<alias> v=2

  `caps` carries id= and alias=; `st` has them on a line of its own (`st id=... alias=...`)
  because its first line is already long. The alias is percent-encoded in all three.

  The compiled-in bridge (ident::FIRST_BRIDGE) is used only by the first bar
  (F0:9E:9E:B2:A8:28), and only if no pairing was ever saved. So today's bar works
  as it always has. Any other bar starts unpaired and says hello.

  The pairing and the alias are in their own namespace ("barid"), apart from the
  tuning parameters, so `forget` leaves them alone. A full-chip flash erases them.

  No line in either direction is over 240 bytes. Received packets that are longer,
  or hold control characters, are ignored.
*/
#pragma once

#include <Arduino.h>
#include <Preferences.h>
#include <WiFi.h>
#include <esp_now.h>
#include <esp_wifi.h>
#include <esp_mac.h>
#include "ident.h"
#include "link_logic.h"

static const uint8_t BROADCAST[6] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
// Both ends must be on the same channel. Neither is associated with an access
// point, so nothing negotiates it — it is fixed at both ends and must match.
// A mismatch is not an error: the send succeeds and the delivery callback
// reports failure, which reads as "the other board is off".
static const uint8_t LINK_CHANNEL = 1;
static bool linkUp = false;

// Who this bar is and whom it obeys. Only loop() and setup() write these. The radio
// callback reads them from the WiFi task, so every write there and every read in the
// callback is under linkMux.
static portMUX_TYPE   linkMux = portMUX_INITIALIZER_UNLOCKED;
static uint8_t        ownMac[6];
static ident::Pairing me;
static bool           pairingSaved = false;        // false: `me` came from a default
static bool           unpairing = false;           // saved as unpaired, last reply still going out
static uint32_t       unpairAt = 0;
static const uint32_t UNPAIR_WAIT_MS = 1000;
static String         alias_;
static uint32_t       helloAt = 0;
static const uint32_t HELLO_MS = 30000, HELLO_JITTER_MS = 5000;

// Set whenever a handler has already answered by air, so the generic ack does not
// fire a second packet on its heels.
//
// ESP-NOW sends are asynchronous. Queuing a second before the first has completed
// loses BOTH — which showed up as `st` replying perfectly over serial and saying
// nothing at all over the radio, while the delivery callback still reported
// success. So replies go through a small queue that sends the next only after the
// previous send has COMPLETED (`st` is now two lines).
static bool linkReplied = false;

// Mark a line answered without answering. Some commands must NOT reply: a track
// load is 28 chunks and a position update arrives every 2s, and acking those floods
// the link. The first track push failed exactly this way: all 28 chunks arrived and
// the `trk end` confirmation was lost among the acks they provoked.
static void linkQuiet() { linkReplied = true; }

static const int TXQ = 10;
static String   txq[TXQ];
static int      txHead = 0, txCount = 0;
static volatile bool txBusy = false;
static uint32_t txAt = 0;
static const uint32_t TX_GAP_MS = 25;

static void dropQueued() {
  while (txCount) { txq[txHead] = ""; txHead = (txHead + 1) % TXQ; txCount--; }
}

// An unpaired bar says nothing here: `hello` is all it sends. The longest `st` works
// out at about 219 bytes, so `trk=` and `clip=` at its end are safe. If `st` grows,
// check it again: the box reads those before a show.
static void linkSend(const String& s) {
  if (!linkUp || !me.paired || unpairing) return;
  linkReplied = true;
  if (txCount >= TXQ) return;                              // drop, never block
  size_t n = ident::clipLen(s.c_str(), s.length());
  if (n < s.length()) Serial.println(F("(reply over 240 bytes: cut short on the radio)"));
  txq[(txHead + txCount) % TXQ] = s.substring(0, n);
  txCount++;
}

// Printed on USB and sent to the bridge.
static void linkReply(const String& m) { Serial.println(m); linkSend(m); }

static void onSent(const esp_now_send_info_t* info, esp_now_send_status_t status) {
  (void)info; (void)status;
  txBusy = false;
}

static void pumpTx() {
  if (!txCount) return;
  uint32_t now = millis();
  if (txBusy && now - txAt > 150) txBusy = false;          // a callback that never came
  if (txBusy || now - txAt < TX_GAP_MS) return;
  String& s = txq[txHead];
  txBusy = true;
  txAt = now;
  esp_now_send(me.bridge, (const uint8_t*)s.c_str(), s.length());
  s = "";
  txHead = (txHead + 1) % TXQ;
  txCount--;
}

// One received line WITH its sender. Filled by the radio callback, emptied by loop(),
// both under linkMux.
static bool     rxPending = false;
static char     rxBuf[ident::MAX_LINE + 1];
static int      rxLen = 0;
static uint8_t  rxMac[6];

// Packets not taken, by reason. `show` prints them. Written only by the callback.
static volatile uint32_t rxNotBridge = 0, rxBadLength = 0, rxBusy = 0;

// Runs in the WiFi task, so it must not touch FastLED, flash or Arduino code: check,
// copy, leave. ESP-NOW hands us any unencrypted packet on the channel, broadcasts
// included, so without the check a servo board announcing itself with `hello` would
// be acked as a command and could cost us a cue.
static void onRecv(const esp_now_recv_info_t* info, const uint8_t* data, int len) {
  portENTER_CRITICAL(&linkMux);
  switch (barlink::judge(me, unpairing, info->src_addr, data, len, rxPending)) {
    case barlink::RX_NOT_BRIDGE: rxNotBridge = rxNotBridge + 1; break;
    case barlink::RX_BAD_LENGTH: rxBadLength = rxBadLength + 1; break;
    case barlink::RX_BUSY:       rxBusy = rxBusy + 1;           break;  // drop rather than tear a line
    case barlink::RX_TAKE:
      memcpy(rxBuf, data, len);
      rxBuf[len] = 0;
      rxLen = len;
      memcpy(rxMac, info->src_addr, 6);
      rxPending = true;
      break;
  }
  portEXIT_CRITICAL(&linkMux);
}

// Copies the waiting line out, so the buffer is free again before it is acted on. It
// was checked when it arrived; it is checked again because the pairing may have
// changed while it waited.
static bool takeLine(char* text, ident::Origin& from) {
  bool got = false;
  portENTER_CRITICAL(&linkMux);
  if (rxPending) {
    memcpy(text, rxBuf, rxLen + 1);
    from.src = ident::FROM_RADIO;
    memcpy(from.mac, rxMac, 6);
    got = !unpairing && ident::accepts(me, rxMac, (const uint8_t*)rxBuf, rxLen);
    rxPending = false;
  }
  portEXIT_CRITICAL(&linkMux);
  return got;
}

// -- the saved pairing and alias. Not in the parameters' namespace: `forget` clears
// that one, and would bring back the compiled-in bridge after an `unpair`.
static Preferences    idPrefs;
static const char*    ID_NS = "barid";

static void loadIdentity() {
  // The station MAC, read without the radio running. Not the access point's, which differs.
  if (esp_read_mac(ownMac, ESP_MAC_WIFI_STA) != ESP_OK) memset(ownMac, 0, 6);
  ident::Stored  stored = ident::UNREADABLE;
  ident::Pairing saved;
  memset(&saved, 0, sizeof saved);
  // Opened for WRITING: that creates the namespace on the first boot. So a failure
  // means the storage is broken, not that nothing was ever saved.
  if (idPrefs.begin(ID_NS, false)) {
    if (!idPrefs.isKey("pair")) stored = ident::NEVER_SAVED;
    else if (idPrefs.getBytesLength("pair") == sizeof saved
             && idPrefs.getBytes("pair", &saved, sizeof saved) == sizeof saved) stored = ident::SAVED;
    if (idPrefs.isKey("alias")) alias_ = idPrefs.getString("alias", "");
    idPrefs.end();
  }
  if (!ident::aliasOk(alias_.c_str())) alias_ = "";
  me = ident::atBoot(stored, saved, ownMac);
  pairingSaved = stored == ident::SAVED && ident::usable(saved, ownMac);
  if (stored != ident::NEVER_SAVED && !pairingSaved)
    Serial.println(F("pairing  : saved one unreadable - starting UNPAIRED"));
}

static bool savePairing(const ident::Pairing& p) {
  if (!idPrefs.begin(ID_NS, false)) return false;
  bool ok = idPrefs.putBytes("pair", &p, sizeof p) == sizeof p;
  idPrefs.end();
  return ok;
}

static bool saveAlias(const String& a) {
  if (!idPrefs.begin(ID_NS, false)) return false;
  // putString returns the length, so an empty alias looks like a failure. Remove it instead.
  bool ok = a.length() ? idPrefs.putString("alias", a) == a.length()
                       : (!idPrefs.isKey("alias") || idPrefs.remove("alias"));
  idPrefs.end();
  return ok;
}

static void setPairing(const ident::Pairing& p) {
  portENTER_CRITICAL(&linkMux);
  me = p;
  portEXIT_CRITICAL(&linkMux);
}

static void helloSoon() { helloAt = millis() + 500 + esp_random() % 2000; }

static bool addPeer(const uint8_t* mac) {
  esp_now_peer_info_t peer = {};
  memcpy(peer.peer_addr, mac, 6);
  peer.channel = LINK_CHANNEL;
  peer.ifidx = WIFI_IF_STA;                  // the ID and the bridge's table use this interface's MAC
  peer.encrypt = false;
  return esp_now_add_peer(&peer) == ESP_OK;
}

static String idFields() {
  char enc[ident::ALIAS_ENC];
  ident::encodeAlias(alias_.c_str(), enc);
  return String("id=") + me.id + " alias=" + enc;
}

// For `show`: who this is and whom it obeys.
static void printIdentity() {
  Serial.print  (F("board    : ")); Serial.println(idFields());
  if (me.paired)
    Serial.printf("bridge   : %02X:%02X:%02X:%02X:%02X:%02X%s\n", me.bridge[0], me.bridge[1], me.bridge[2],
                  me.bridge[3], me.bridge[4], me.bridge[5], pairingSaved ? "" : " (compiled in)");
  else
    Serial.println(F("bridge   : none, saying hello"));
}

static void linkBegin() {
  WiFi.mode(WIFI_STA);
  WiFi.disconnect();
  esp_wifi_set_channel(LINK_CHANNEL, WIFI_SECOND_CHAN_NONE);
  if (esp_now_init() != ESP_OK) {
    Serial.println(F("ESP-NOW init FAILED — serial still works"));
    return;
  }
  esp_now_register_recv_cb(onRecv);
  esp_now_register_send_cb(onSent);
  if (!addPeer(BROADCAST)) Serial.println(F("could not add the broadcast peer: no hello if unpaired"));
  if (me.paired && !addPeer(me.bridge)) {
    Serial.println(F("could not add bridge as peer"));
    return;
  }
  linkUp = true;
  helloSoon();
}

// Only an unpaired bar announces itself. The random part keeps two boards powered
// together from talking over each other every time.
static void helloTick() {
  if (!linkUp || me.paired || unpairing) return;
  uint32_t now = millis();
  if ((int32_t)(now - helloAt) < 0) return;
  if (txBusy && now - txAt <= 150) return;
  String h = "hello dev=bar " + idFields() + " v=2";
  txBusy = true;
  txAt = now;
  if (esp_now_send(BROADCAST, (const uint8_t*)h.c_str(), h.length()) != ESP_OK) txBusy = false;
  Serial.println(h);
  helloAt = now + HELLO_MS + esp_random() % HELLO_JITTER_MS;
}

// `unpair` is already saved. Keep the bridge only until the reply has gone out.
static void unpairTick() {
  if (!unpairing) return;
  if ((txCount || txBusy) && millis() - unpairAt < UNPAIR_WAIT_MS) return;
  esp_now_del_peer(me.bridge);
  dropQueued();
  ident::Pairing p = me;
  p.paired = 0;
  memset(p.bridge, 0, 6);
  portENTER_CRITICAL(&linkMux);
  me = p;
  unpairing = false;
  rxPending = false;
  portEXIT_CRITICAL(&linkMux);
  helloSoon();
  Serial.println(F("pairing  : none. Saying hello until a bridge sends `pair`"));
}

static void pairCommand(const String& id, const ident::Origin& from) {
  if (from.src != ident::FROM_RADIO) { Serial.println(F("pair err radio-only")); return; }
  if (!ident::ownId(ownMac, id.c_str())) {
    linkReply("pair err bad-id");            // on the radio only if already paired
    return;
  }
  bool same = me.paired && !memcmp(me.bridge, from.mac, 6);
  if (me.paired && !same) return;            // accepts() already refused it; never rely on one check
  if (same && pairingSaved && id == me.id) { linkReply("paired " + id); return; }   // a repeat writes nothing

  ident::Pairing p;
  memset(&p, 0, sizeof p);
  p.version = ident::PAIRING_VERSION;
  p.paired = 1;
  memcpy(p.bridge, from.mac, 6);
  memcpy(p.id, id.c_str(), id.length() + 1);               // ownId() passed, so it fits
  if (!same && !addPeer(from.mac)) { Serial.println(F("pair err radio")); return; }
  if (!savePairing(p)) {                                   // not saved = not paired
    if (!same) esp_now_del_peer(from.mac);
    linkReply("pair err save");
    return;
  }
  pairingSaved = true;
  setPairing(p);
  linkReply("paired " + id);
}

static void unpairCommand() {
  if (unpairing) return;
  if (!me.paired) { Serial.println(String("unpaired ") + me.id); return; }
  ident::Pairing p = me;
  p.paired = 0;
  memset(p.bridge, 0, 6);
  if (!savePairing(p)) { linkReply("unpair err save"); return; }
  pairingSaved = true;
  dropQueued();                                            // the reply goes next
  linkReply(String("unpaired ") + me.id);
  portENTER_CRITICAL(&linkMux);
  unpairing = true;                                        // nothing more in or out but that reply
  portEXIT_CRITICAL(&linkMux);
  unpairAt = millis();
}

static void aliasCommand(const String& text) {
  if (text.length() && text != alias_) {
    if (!ident::aliasOk(text.c_str())) { linkReply("alias err: up to 32 bytes, no control characters"); return; }
    if (!saveAlias(text)) { linkReply("alias err save"); return; }
    alias_ = text;
  }
  char enc[ident::ALIAS_ENC];
  ident::encodeAlias(alias_.c_str(), enc);
  linkReply(String("ok alias=") + enc);
}

// The link's own commands. True if `verb` was one of them.
static bool linkCommand(const String& verb, const String& rest, const ident::Origin& from) {
  if (verb == "pair")   { pairCommand(rest, from); return true; }
  if (verb == "unpair") { unpairCommand(); return true; }
  if (verb == "alias")  { aliasCommand(rest); return true; }
  return false;
}

// Call every pass of loop(), before anything that can return early. Sends what is
// queued, finishes an unpair, says hello if unpaired, and hands at most one received
// line to `handle`. A line the handler did not answer gets `ack <line>`, which is what
// lets the box know a cue landed.
static void linkService(void (*handle)(String, const ident::Origin&)) {
  pumpTx();
  unpairTick();
  helloTick();

  static char rxText[ident::MAX_LINE + 1];
  ident::Origin from;
  if (!takeLine(rxText, from)) return;
  String line(rxText);
  // Echo the verb, not the payload. A track chunk is ~215 characters and there are
  // 28 of them; echoing the lot is 6 kB of USB traffic during the one operation
  // that must not be interrupted.
  Serial.print(F("rf> "));
  if (line.startsWith("trk d ")) Serial.println(line.substring(0, 12));
  else                           Serial.println(line);
  linkReplied = false;
  handle(line, from);
  if (!linkReplied) linkSend("ack " + line);
}
