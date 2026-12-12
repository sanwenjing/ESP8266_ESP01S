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
