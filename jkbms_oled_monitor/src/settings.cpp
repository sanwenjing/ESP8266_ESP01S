#include "settings.h"

#include <Preferences.h>

static Preferences prefs;
static const char *NS = "jkbms";

bool Settings::load(char *mac, size_t macLen, char *name, size_t nameLen, uint8_t *addrType) {
  prefs.begin(NS, true);
  String m = prefs.getString("mac", "");
  String n = prefs.getString("name", "");
  uint8_t t = prefs.getUChar("type", 0);
  prefs.end();

  if (m.length() == 0) return false;

  strncpy(mac, m.c_str(), macLen - 1);
  mac[macLen - 1] = 0;
  strncpy(name, n.c_str(), nameLen - 1);
  name[nameLen - 1] = 0;
  if (addrType) *addrType = t;
  return true;
}

void Settings::save(const char *mac, const char *name, uint8_t addrType) {
  prefs.begin(NS, false);
  prefs.putString("mac", mac);
  prefs.putString("name", name);
  prefs.putUChar("type", addrType);
  prefs.end();
}

void Settings::clear() {
  prefs.begin(NS, false);
  prefs.clear();
  prefs.end();
}

// ---- 蓝牙密码（独立命名空间，clear() 不会动它）----
static const char *NS_PIN = "jkpin";

bool Settings::loadPin(char *out, size_t outLen) {
  prefs.begin(NS_PIN, true);
  String p = prefs.getString("pin", "");
  prefs.end();
  if (p.length() == 0 || p.length() >= outLen) return false;
  strncpy(out, p.c_str(), outLen - 1);
  out[outLen - 1] = 0;
  return out[0] != 0;
}

void Settings::savePin(const char *pin) {
  prefs.begin(NS_PIN, false);
  prefs.putString("pin", pin);
  prefs.end();
}

void Settings::clearPin() {
  prefs.begin(NS_PIN, false);
  prefs.remove("pin");
  prefs.end();
}

// ---- BLE 配对成功标记（v0.12.9，同一个 "jkpin" 命名空间）----
bool Settings::loadPaired() {
  prefs.begin(NS_PIN, true);
  bool v = prefs.getBool("paired", false);
  prefs.end();
  return v;
}

void Settings::savePaired(bool paired) {
  prefs.begin(NS_PIN, false);
  prefs.putBool("paired", paired);
  prefs.end();
}
