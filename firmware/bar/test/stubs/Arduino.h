// Copied from the Servo-Sensor-board repo (firmware/jaw/test/stubs, f76fe70), with the
// identity namespace renamed. Stand-ins for the Arduino core, flash and radio, so the bar's REAL link.h can be compiled
// and driven on a PC. They mirror only what the sketch calls.
//
// What this CANNOT prove: timing, the WiFi task, real flash, or that these signatures
// match the real core. A compile on the core proves the last; a board the rest.
#pragma once
#include <stdint.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <math.h>
#include <map>
#include <string>
#include <vector>

#define PI 3.14159265f
struct __FlashStringHelper;
#define F(s) (reinterpret_cast<const __FlashStringHelper*>(s))
template <class T, class A, class B> T constrain(T v, A lo, B hi) { return v < (T)lo ? (T)lo : v > (T)hi ? (T)hi : v; }

class String {
 public:
  std::string s;
  String() {}
  String(const char* c) : s(c ? c : "") {}
  String(const std::string& x) : s(x) {}
  explicit String(char c) : s(1, c) {}
  explicit String(int v) : s(std::to_string(v)) {}
  explicit String(unsigned v) : s(std::to_string(v)) {}
  explicit String(long v) : s(std::to_string(v)) {}
  explicit String(unsigned long v) : s(std::to_string(v)) {}
  explicit String(float v, int d = 2) { char b[40]; snprintf(b, sizeof b, "%.*f", d, v); s = b; }
  size_t length() const { return s.size(); }
  const char* c_str() const { return s.c_str(); }
  char operator[](size_t i) const { return i < s.size() ? s[i] : 0; }
  int indexOf(char c, size_t from = 0) const { size_t p = s.find(c, from); return p == s.npos ? -1 : (int)p; }
  String substring(size_t a) const { return a >= s.size() ? String() : String(s.substr(a)); }
  String substring(size_t a, size_t b) const { return a >= s.size() || b <= a ? String() : String(s.substr(a, b - a)); }
  bool startsWith(const char* p) const { return s.compare(0, strlen(p), p) == 0; }
  long toInt() const { return atol(s.c_str()); }
  float toFloat() const { return (float)atof(s.c_str()); }
  void trim() {
    size_t a = s.find_first_not_of(" \t\r\n"), b = s.find_last_not_of(" \t\r\n");
    s = a == s.npos ? "" : s.substr(a, b - a + 1);
  }
  String& operator+=(const String& o) { s += o.s; return *this; }
  String& operator+=(const char* o) { s += o; return *this; }
  String& operator+=(char c) { s += c; return *this; }
  bool operator==(const String& o) const { return s == o.s; }
  bool operator==(const char* o) const { return s == o; }
  bool operator!=(const String& o) const { return s != o.s; }
  bool operator!=(const char* o) const { return s != o; }
};
inline String operator+(const String& a, const String& b) { return String(a.s + b.s); }
inline String operator+(const String& a, const char* b) { return String(a.s + b); }
inline String operator+(const String& a, int b) { return String(a.s + std::to_string(b)); }
inline String operator+(const char* a, const String& b) { return String(a + b.s); }

// ---- time, owned by the test
extern uint32_t g_now;
inline uint32_t millis() { return g_now; }
inline uint32_t micros() { return g_now * 1000u; }
inline void delay(uint32_t ms) { g_now += ms; }
inline uint32_t esp_random() { return 12345u; }

// ---- serial
struct FakeSerial {
  std::string out, in;
  size_t pos = 0;
  void begin(long) {}
  void setTxTimeoutMs(int) {}
  explicit operator bool() const { return true; }
  int available() { return (int)(in.size() - pos); }
  int read() { return available() ? (unsigned char)in[pos++] : -1; }
  void print(const String& v) { out += v.s; }
  void print(const char* v) { out += v; }
  void print(const __FlashStringHelper* v) { out += reinterpret_cast<const char*>(v); }
  void print(char c) { out += c; }
  void print(float v, int d) { out += String(v, d).s; }
  void println() { out += "\n"; }
  template <class T> void println(const T& v) { print(v); println(); }
  void println(const char* v) { print(v); println(); }
  void println(float v, int d) { print(v, d); println(); }
  void printf(const char* f, ...) {
    char b[512]; va_list a; va_start(a, f); vsnprintf(b, sizeof b, f, a); va_end(a); out += b;
  }
};
extern FakeSerial Serial;

// ---- pins and PWM
enum { D0 = 2, D1 = 3, D2 = 4, D3 = 5, D4 = 6, D5 = 7, D6 = 21, D7 = 20, D8 = 8, D9 = 9, D10 = 10 };
enum { LOW = 0, HIGH = 1, OUTPUT = 1, INPUT_PULLUP = 2 };
extern int g_pin[64];
inline void pinMode(int, int) {}
inline void digitalWrite(int, int) {}
inline int  digitalRead(int p) { return g_pin[p]; }
inline bool ledcAttach(int, uint32_t, uint8_t) { return true; }
inline bool ledcWrite(int, uint32_t) { return true; }
inline bool ledcDetach(int) { return true; }

// ---- FreeRTOS critical sections. Counted: an unbalanced one would hang a real board.
typedef int portMUX_TYPE;
#define portMUX_INITIALIZER_UNLOCKED 0
extern int g_crit;
inline void portENTER_CRITICAL(portMUX_TYPE*) { g_crit++; }
inline void portEXIT_CRITICAL(portMUX_TYPE*) { g_crit--; }

typedef int esp_err_t;
#define ESP_OK 0
#define ESP_FAIL -1
#define ESP_MAC_WIFI_STA 0
extern uint8_t g_mac[6];
inline esp_err_t esp_read_mac(uint8_t* m, int) { memcpy(m, g_mac, 6); return ESP_OK; }

// ---- saved settings (NVS): namespace -> key -> bytes
typedef std::map<std::string, std::map<std::string, std::string>> Nvs;
extern Nvs  g_nvs;
extern bool g_nvsBroken, g_nvsWriteFails;
extern int  g_idWrites;                    // writes to the identity namespace
class Preferences {
  std::string ns; bool ro = true;
  bool put(const char* k, const std::string& v) {
    if (ro || g_nvsWriteFails) return false;
    if (ns == "barid") g_idWrites++;
    g_nvs[ns][k] = v; return true;
  }
 public:
  bool begin(const char* n, bool readOnly) {
    if (g_nvsBroken || (readOnly && !g_nvs.count(n))) return false;
    ns = n; ro = readOnly; g_nvs[ns]; return true;
  }
  void end() {}
  void clear() { g_nvs[ns].clear(); }
  bool isKey(const char* k) { return g_nvs[ns].count(k); }
  bool remove(const char* k) { if (ns == "barid") g_idWrites++; return g_nvs[ns].erase(k); }
  size_t putUShort(const char* k, uint16_t v) { return put(k, std::string((char*)&v, 2)) ? 2 : 0; }
  uint16_t getUShort(const char* k, uint16_t d) {
    if (!g_nvs[ns].count(k)) return d;
    uint16_t v; memcpy(&v, g_nvs[ns][k].data(), 2); return v;
  }
  size_t putBytes(const char* k, const void* p, size_t n) { return put(k, std::string((const char*)p, n)) ? n : 0; }
  size_t getBytesLength(const char* k) { return isKey(k) ? g_nvs[ns][k].size() : 0; }
  size_t getBytes(const char* k, void* p, size_t n) {
    if (!isKey(k) || g_nvs[ns][k].size() > n) return 0;
    memcpy(p, g_nvs[ns][k].data(), g_nvs[ns][k].size()); return g_nvs[ns][k].size();
  }
  size_t putString(const char* k, const String& v) { return put(k, v.s) ? v.length() : 0; }
  String getString(const char* k, const char* d) { return isKey(k) ? String(g_nvs[ns][k]) : String(d); }
};

// ---- files: none. The track stays in RAM, and the sketch must cope.
struct File {
  explicit operator bool() const { return false; }
  size_t write(const uint8_t*, size_t) { return 0; }
  size_t read(uint8_t*, size_t) { return 0; }
  void close() {}
};
struct FakeFS {
  bool begin(bool) { return true; }
  bool exists(const char*) { return false; }
  bool remove(const char*) { return true; }
  File open(const char*, const char*) { return File(); }
};
extern FakeFS LittleFS;

// ---- the radio
#define WIFI_STA 1
#define WIFI_IF_STA 0
#define WIFI_SECOND_CHAN_NONE 0
struct FakeWiFi {
  void mode(int) {}
  void disconnect() {}
  String macAddress() { return String("(stub)"); }
};
extern FakeWiFi WiFi;
inline int esp_wifi_set_channel(uint8_t, int) { return 0; }

typedef enum { ESP_NOW_SEND_SUCCESS = 0, ESP_NOW_SEND_FAIL } esp_now_send_status_t;
struct esp_now_send_info_t { uint8_t* des_addr; };
struct esp_now_recv_info_t { uint8_t* src_addr; uint8_t* des_addr; };
struct esp_now_peer_info_t { uint8_t peer_addr[6]; uint8_t channel; int ifidx; bool encrypt; };
typedef void (*esp_now_send_cb_t)(const esp_now_send_info_t*, esp_now_send_status_t);
typedef void (*esp_now_recv_cb_t)(const esp_now_recv_info_t*, const uint8_t*, int);

struct Sent { std::string to, data; uint32_t at; };
extern std::vector<Sent> g_sent;
extern std::map<std::string, int> g_peers;
extern bool g_addPeerFails, g_noCallback;
extern int  g_pendingCb;
extern esp_now_send_cb_t g_sendCb;
extern esp_now_recv_cb_t g_recvCb;
inline std::string key(const uint8_t* m) { return std::string((const char*)m, 6); }
inline esp_err_t esp_now_init() { return ESP_OK; }
inline esp_err_t esp_now_register_send_cb(esp_now_send_cb_t f) { g_sendCb = f; return ESP_OK; }
inline esp_err_t esp_now_register_recv_cb(esp_now_recv_cb_t f) { g_recvCb = f; return ESP_OK; }
inline esp_err_t esp_now_add_peer(const esp_now_peer_info_t* p) {
  if (g_addPeerFails || g_peers.count(key(p->peer_addr))) return ESP_FAIL;
  g_peers[key(p->peer_addr)] = 1; return ESP_OK;
}
inline esp_err_t esp_now_del_peer(const uint8_t* m) { return g_peers.erase(key(m)) ? ESP_OK : ESP_FAIL; }
inline esp_err_t esp_now_send(const uint8_t* m, const uint8_t* d, size_t n) {
  if (!g_peers.count(key(m))) return ESP_FAIL;           // as the real one: not a peer, not sent
  g_sent.push_back({key(m), std::string((const char*)d, n), g_now});
  if (!g_noCallback) g_pendingCb++;
  return ESP_OK;
}
