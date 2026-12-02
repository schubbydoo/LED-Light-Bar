/*
  strangertest — plays a board that the bar and the bridge do not know.

  For a SPARE XIAO ESP32C3 only. It checks, on real radios, that the bar ignores
  everyone but its bridge, and that the bridge never shows a stranger's words as
  the bar's. How to run it: firmware/README.md, "Testing with a stranger".

  SAFE BY DEFAULT
    - The radio stays off until one of the commands below that sends.
    - It refuses to send if it finds it is running on the bar, the bridge or the Yeti.
    - It never sends to the Yeti directly. Its broadcasts (only ever `hello`) do
      reach the Yeti, which ignores them because it is paired.
    - If the bar's check failed, the worst it could do is set yellow to 0.41, which
      is not saved: `set yellow 0.40` or a restart puts it back.
    - Each flood ends by itself, after 30 s at most.

  COMMANDS
    mac          this board's MAC and ID (does not start the radio)
    bar          to the bar: `st`, then `set yellow 0.41`
    hello        one proper hello, broadcast
    fake         to the bridge: lines made to look like the bar, the Yeti and the bridge
    badhello     to the bridge: hellos it must not pass on
    big          to the bridge: 250 and then 251 bytes
    flood <s>    hello broadcasts, 50 a second, for 1 to 30 s
    noise <s>    other text to the bridge, 50 a second, for 1 to 30 s
    stop         end a flood

  "delivered" means the other radio received the packet. It does NOT mean the
  firmware there acted on it. That is the point: the bar's radio must receive the
  packet, and its firmware must then ignore it. If it says NOT delivered, the test
  has shown nothing, so move the board closer and try again.
*/

#include <WiFi.h>
#include <esp_now.h>
#include <esp_wifi.h>
#include <esp_mac.h>

static const uint8_t BAR[6]    = {0xF0, 0x9E, 0x9E, 0xB2, 0xA8, 0x28};
static const uint8_t BRIDGE[6] = {0xF0, 0x9E, 0x9E, 0xB2, 0x3D, 0x38};
static const uint8_t YETI[6]   = {0x44, 0xB1, 0x76, 0x5F, 0xB4, 0x28};
static const uint8_t ALL[6]    = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
static const uint8_t LINK_CHANNEL = 1;

static const uint32_t FLOOD_EVERY_MS = 20;
static const long     FLOOD_MAX_S    = 30;

static uint8_t own[6];
static char    id[16];
static bool    radioUp = false;

static volatile bool sendDone = false, sendOk = false;
static void onSent(const esp_now_send_info_t*, esp_now_send_status_t status) {
  sendOk = (status == ESP_NOW_SEND_SUCCESS);
  sendDone = true;
}

static bool isKnownBoard() {
  return !memcmp(own, BAR, 6) || !memcmp(own, BRIDGE, 6) || !memcmp(own, YETI, 6);
}

static bool addPeer(const uint8_t* mac) {
  esp_now_peer_info_t p = {};
  memcpy(p.peer_addr, mac, 6);
  p.channel = LINK_CHANNEL;
  p.encrypt = false;
  return esp_now_add_peer(&p) == ESP_OK;
}

static bool startRadio() {
  if (isKnownBoard()) {
    Serial.println("REFUSED: this is the bar, the bridge or the Yeti. Use a spare board.");
    return false;
  }
  if (radioUp) return true;
  WiFi.mode(WIFI_STA);
  WiFi.disconnect();
  esp_wifi_set_channel(LINK_CHANNEL, WIFI_SECOND_CHAN_NONE);
  if (esp_now_init() != ESP_OK) { Serial.println("ESP-NOW did not start"); return false; }
  esp_now_register_send_cb(onSent);
  if (!addPeer(BAR) || !addPeer(BRIDGE) || !addPeer(ALL)) {
    Serial.println("could not add the peers");
    esp_now_deinit();
    return false;
  }
  radioUp = true;
  return true;
}

// Sends one packet and waits for its report, so two are never in flight.
// Returns 1 delivered, 0 not delivered, -1 refused or never reported.
static int sendWait(const uint8_t* mac, const char* data, size_t len) {
  sendDone = false;
  esp_err_t e = esp_now_send(mac, (const uint8_t*)data, len);
  if (e != ESP_OK) {
    Serial.printf("  send refused: %s\n", esp_err_to_name(e));
    return -1;
  }
  uint32_t t0 = millis();
  while (!sendDone && millis() - t0 < 300) delay(1);
  if (!sendDone) { Serial.println("  no send report"); return -1; }
  return sendOk ? 1 : 0;
}

static void sendShown(const char* to, const uint8_t* mac, const char* data, size_t len, const char* what) {
  int r = sendWait(mac, data, len);
  Serial.printf("to %s: %s -> %s\n", to, what,
                r < 0 ? "NOT SENT" : mac[0] == 0xFF ? "sent (a broadcast is never confirmed)"
                : r ? "delivered" : "NOT delivered");
  delay(80);                               // longer than the 60 ms the receivers were proven with
}
static void sendText(const char* to, const uint8_t* mac, const char* text, const char* what) {
  sendShown(to, mac, text, strlen(text), what);
}

static String hello(const char* useId, const char* alias) {
  return String("hello dev=jaw id=") + useId + " alias=" + alias + " v=2";
}

// -- floods: run from loop(), so `stop` still works and they survive the host
// closing the port
static char     flooding = 0;              // 'h' hello, 'n' noise, 0 none
static uint32_t floodUntil = 0, floodNext = 0, floodSent = 0, floodBad = 0;

static void endFlood() {
  if (!flooding) return;
  flooding = 0;
  Serial.printf("flood over: %lu sent, %lu failed\n", (unsigned long)floodSent, (unsigned long)floodBad);
}

static void startFlood(char kind, const String& arg) {
  long s = arg.toInt();
  if (s < 1 || s > FLOOD_MAX_S) { Serial.printf("give a time from 1 to %ld seconds\n", FLOOD_MAX_S); return; }
  if (!startRadio()) return;
  endFlood();
  flooding = kind;
  floodSent = floodBad = 0;
  floodNext = millis();
  floodUntil = floodNext + (uint32_t)s * 1000;
  Serial.printf("flooding for %ld s\n", s);
}

static void serviceFlood() {
  if (!flooding) return;
  uint32_t now = millis();
  if ((int32_t)(now - floodUntil) >= 0) { endFlood(); return; }
  if ((int32_t)(now - floodNext) < 0) return;
  floodNext = now + FLOOD_EVERY_MS;
  String t = flooding == 'h' ? hello(id, "Stranger") : String("stranger noise");
  int r = sendWait(flooding == 'h' ? ALL : BRIDGE, t.c_str(), t.length());
  if (r == 1) floodSent++; else floodBad++;
}

// ---------------------------------------------------------------------------

static void handleLine(String line) {
  line.trim();
  if (!line.length()) return;
  int sp = line.indexOf(' ');
  String verb = sp < 0 ? line : line.substring(0, sp);
  String rest = sp < 0 ? String("") : line.substring(sp + 1);

  if (verb == "mac") {
    Serial.printf("stranger %02X:%02X:%02X:%02X:%02X:%02X id=%s radio=%s%s\n",
                  own[0], own[1], own[2], own[3], own[4], own[5], id,
                  radioUp ? "on" : "off", isKnownBoard() ? " KNOWN BOARD, will not send" : "");
    return;
  }
  if (verb == "stop")  { endFlood(); Serial.println("stopped"); return; }
  if (verb == "flood") { startFlood('h', rest); return; }
  if (verb == "noise") { startFlood('n', rest); return; }

  bool known = verb == "bar" || verb == "hello" || verb == "fake" || verb == "badhello" || verb == "big";
  if (!known) {
    Serial.println("? commands: mac | bar | hello | fake | badhello | big | flood <s> | noise <s> | stop");
    return;
  }
  if (flooding) { Serial.println("a flood is running: `stop` it first"); return; }
  if (!startRadio()) return;

  if (verb == "bar") {
    sendText("bar", BAR, "st", "st");
    sendText("bar", BAR, "set yellow 0.41", "set yellow 0.41");
  } else if (verb == "hello") {
    String h = hello(id, "Stranger%20Test");
    sendText("all", ALL, h.c_str(), h.c_str());
  } else if (verb == "fake") {
    sendText("bridge", BRIDGE, "st amb=FAKE trk ok 1 1 saved ack set yellow 0.99", "a fake bar reply");
    sendText("bridge", BRIDGE, "jaw> ev sensor 1 1 60001", "a fake Yeti sensor");
    sendText("bridge", BRIDGE, "x\r\nbar> st amb=FAKE\r\n-> ok FAKE", "fake extra lines");
  } else if (verb == "badhello") {
    String h = hello("ss000000", "FAKE");               // another board's ID
    sendText("bridge", BRIDGE, h.c_str(), "hello with another board's ID");
    h = hello(id, "FAKE%0Abar>");
    sendText("bridge", BRIDGE, h.c_str(), "hello with an encoded newline");
    h = hello(id, "FAKE\nbar> st amb=FAKE");
    sendText("bridge", BRIDGE, h.c_str(), "hello with a real newline");
    h = hello(id, "FAKE") + " extra";
    sendText("bridge", BRIDGE, h.c_str(), "hello with text after it");
  } else {                                              // big
    static char x[251];
    memset(x, 'F', sizeof x);
    sendShown("bridge", BRIDGE, x, 250, "250 bytes");
    sendShown("bridge", BRIDGE, x, 251, "251 bytes");
  }
}

void setup() {
  Serial.begin(115200);
  Serial.setTxTimeoutMs(0);                 // never block on a port nobody is reading
  uint32_t t0 = millis();
  while (!Serial && millis() - t0 < 1500) delay(10);
  if (esp_read_mac(own, ESP_MAC_WIFI_STA) != ESP_OK) memset(own, 0, 6);
  snprintf(id, sizeof id, "ss%02x%02x%02x", own[3], own[4], own[5]);
  Serial.println();
  Serial.println("=== strangertest: radio OFF until a command that sends ===");
  handleLine("mac");
}

void loop() {
  static String buf;
  static bool tooLong = false;
  while (Serial.available()) {
    char c = (char)Serial.read();
    if (c == '\n' || c == '\r') {
      if (tooLong) Serial.println("line too long, ignored"); else handleLine(buf);
      buf = "";
      tooLong = false;
    } else if (buf.length() < 60) buf += c;
    else tooLong = true;
  }
  serviceFlood();
  delay(1);
}
