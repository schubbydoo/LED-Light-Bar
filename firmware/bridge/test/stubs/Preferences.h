// The saved settings. `g_flash` outlives a pretend restart, as real flash does.
#pragma once
#include "Arduino.h"

struct FakeFlash {
  std::map<std::string, std::string> data;
  bool failBegin = false, failPut = false;
  int  puts = 0;
};
extern FakeFlash g_flash;

struct Preferences {
  std::string ns;
  bool begin(const char* name, bool) { ns = std::string(name) + "/"; return !g_flash.failBegin; }
  void end() {}
  bool isKey(const char* k) { return g_flash.data.count(ns + k) > 0; }
  size_t getBytesLength(const char* k) { return isKey(k) ? g_flash.data[ns + k].size() : 0; }
  size_t getBytes(const char* k, void* buf, size_t max) {
    size_t n = getBytesLength(k);
    if (!n || n > max) return 0;
    memcpy(buf, g_flash.data[ns + k].data(), n);
    return n;
  }
  size_t putBytes(const char* k, const void* v, size_t n) {
    if (g_flash.failPut) return 0;
    g_flash.puts++;
    g_flash.data[ns + k] = std::string((const char*)v, n);
    return n;
  }
};
