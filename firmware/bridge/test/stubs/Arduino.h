// Stand-ins for the Arduino core and the ESP32 radio, so the REAL bridge.ino
// can be compiled and driven on a PC. They mirror only what the sketch calls,
// with the signatures the existing sketches already use against core 3.3.x.
//
// What this CANNOT prove: that those signatures match the real library. Only a
// compile on the real core does that (./flash.sh bridge bridge).
#pragma once
#include <stdint.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <string>
#include <vector>
#include <map>

struct __FlashStringHelper;
#define F(s) (reinterpret_cast<const __FlashStringHelper*>(s))
#define HEX 16

// ---- time: the test owns the clock; delay() advances it -------------------
extern uint32_t g_now;
inline uint32_t millis() { return g_now; }
inline void delay(uint32_t ms) { g_now += ms; }
inline void setCpuFrequencyMhz(int) {}

// ---- critical sections: one thread here, so they only check they are balanced
struct portMUX_TYPE { int depth; };
#define portMUX_INITIALIZER_UNLOCKED {0}
inline void portENTER_CRITICAL(portMUX_TYPE* m) { if (m->depth++) { puts("nested critical section"); abort(); } }
inline void portEXIT_CRITICAL(portMUX_TYPE* m)  { if (--m->depth) { puts("unbalanced critical section"); abort(); } }

// ---- Serial: output captured, input injected ------------------------------
struct FakeSerial {
  std::string out, in;
  size_t inPos = 0;
  size_t txBuf = 256, rxBuf = 256;       // the core's defaults
  bool begun = false, sizedLate = false;
  // How many more bytes the host will take; -1 = no limit. As in the core with the
  // timeout at 0, a write that does not fit is refused whole.
  long room = -1;
  int writes = 0;
  size_t setTxBufferSize(size_t n) { if (begun) sizedLate = true; txBuf = n; return n; }
  size_t setRxBufferSize(size_t n) { if (begun) sizedLate = true; rxBuf = n; return n; }
  size_t write(const uint8_t* b, size_t n) {
    writes++;
    if (room >= 0 && (long)n > room) return 0;
    if (room >= 0) room -= (long)n;
    out.append((const char*)b, n);
    return n;
  }
  void begin(long) { begun = true; }
  void setTxTimeoutMs(int) {}
  explicit operator bool() const { return true; }
  void feed(const std::string& s) { in += s; }
  int available() { return (int)(in.size() - inPos); }
  int read() { return available() ? (unsigned char)in[inPos++] : -1; }
  size_t write(uint8_t c) { out += (char)c; return 1; }
  void print(const char* s) { out += s; }
  void print(const __FlashStringHelper* s) { out += reinterpret_cast<const char*>(s); }
  void print(char c) { out += c; }
  void print(int v)           { out += std::to_string(v); }
  void print(unsigned v)      { out += std::to_string(v); }
  void print(long v)          { out += std::to_string(v); }
  void print(unsigned long v) { out += std::to_string(v); }
  void print(unsigned v, int base) {
    char b[16]; snprintf(b, sizeof b, base == 16 ? "%X" : "%u", v); out += b;
  }
  void println() { out += "\n"; }
  template <class T> void println(T v) { print(v); out += "\n"; }
};
extern FakeSerial Serial;

// ---- WiFi ------------------------------------------------------------------
#define WIFI_STA 1
#define WIFI_SECOND_CHAN_NONE 0
struct FakeWiFi {
  void mode(int) {}
  void disconnect() {}
  uint8_t* macAddress(uint8_t* m) {
    static const uint8_t own[6] = {0xF0, 0x9E, 0x9E, 0xB2, 0x3D, 0x38};
    memcpy(m, own, 6);
    return m;
  }
};
extern FakeWiFi WiFi;
inline int esp_wifi_set_channel(uint8_t, int) { return 0; }

// ---- ESP-NOW ---------------------------------------------------------------
typedef int esp_err_t;
#define ESP_OK 0
#define ESP_FAIL -1
#define ESP_NOW_MAX_DATA_LEN 250
typedef enum { ESP_NOW_SEND_SUCCESS = 0, ESP_NOW_SEND_FAIL } esp_now_send_status_t;
struct esp_now_send_info_t { uint8_t* des_addr; };
struct esp_now_recv_info_t { uint8_t* src_addr; uint8_t* des_addr; };
struct esp_now_peer_info_t { uint8_t peer_addr[6]; uint8_t channel; bool encrypt; };
typedef void (*esp_now_send_cb_t)(const esp_now_send_info_t*, esp_now_send_status_t);
typedef void (*esp_now_recv_cb_t)(const esp_now_recv_info_t*, const uint8_t*, int);

// What the "radio" saw. The test inspects this to check WHAT went to WHOM, WHEN.
struct SentPacket { uint8_t mac[6]; std::string data; uint32_t at; };
extern std::vector<SentPacket> g_sent;
extern esp_now_send_cb_t g_sendCb;
extern esp_now_recv_cb_t g_recvCb;

// The radio's own peer list, and switches to make each call fail.
typedef std::vector<uint8_t> MacVec;
struct FakeRadio {
  std::vector<MacVec> peers;
  bool up = false;
  int  inits = 0, deinits = 0;
  bool failInit = false, failAdd = false, failDel = false, failSend = false;
  bool has(const uint8_t* m) const {
    for (size_t i = 0; i < peers.size(); i++) if (!memcmp(peers[i].data(), m, 6)) return true;
    return false;
  }
};
extern FakeRadio g_radio;

inline esp_err_t esp_now_init() {
  g_radio.inits++;
  if (g_radio.failInit) return ESP_FAIL;
  g_radio.up = true;
  return ESP_OK;
}
inline esp_err_t esp_now_deinit() {
  g_radio.deinits++;
  g_radio.up = false;
  g_radio.peers.clear();
  return ESP_OK;
}
inline esp_err_t esp_now_register_send_cb(esp_now_send_cb_t cb) { g_sendCb = cb; return ESP_OK; }
inline esp_err_t esp_now_register_recv_cb(esp_now_recv_cb_t cb) { g_recvCb = cb; return ESP_OK; }
inline bool esp_now_is_peer_exist(const uint8_t* mac) { return g_radio.has(mac); }
inline esp_err_t esp_now_add_peer(const esp_now_peer_info_t* p) {
  if (!g_radio.up || g_radio.failAdd || g_radio.has(p->peer_addr)) return ESP_FAIL;
  g_radio.peers.push_back(MacVec(p->peer_addr, p->peer_addr + 6));
  return ESP_OK;
}
inline esp_err_t esp_now_del_peer(const uint8_t* mac) {
  if (!g_radio.up || g_radio.failDel) return ESP_FAIL;
  for (size_t i = 0; i < g_radio.peers.size(); i++)
    if (!memcmp(g_radio.peers[i].data(), mac, 6)) { g_radio.peers.erase(g_radio.peers.begin() + i); return ESP_OK; }
  return ESP_FAIL;
}
inline esp_err_t esp_now_send(const uint8_t* mac, const uint8_t* data, size_t len) {
  if (!g_radio.up || g_radio.failSend || !g_radio.has(mac)) return ESP_FAIL;
  SentPacket s; memcpy(s.mac, mac, 6); s.data.assign((const char*)data, len); s.at = g_now;
  g_sent.push_back(s);
  return ESP_OK;
}
