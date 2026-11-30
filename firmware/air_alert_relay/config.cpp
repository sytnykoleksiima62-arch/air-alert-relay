#include <Preferences.h>

#include "app.h"
#include "secrets.h"

Config cfg;

static Preferences prefs;

static const struct {
  const char* name;
  uint8_t bit;
} TYPES[] = {
    {"AIR", AT_AIR},           {"ARTILLERY", AT_ARTILLERY}, {"URBAN_FIGHTS", AT_URBAN_FIGHTS},
    {"CHEMICAL", AT_CHEMICAL}, {"NUCLEAR", AT_NUCLEAR},     {"INFO", AT_INFO},
    {"AIR_YELLOW", AT_AIR_YELLOW},
};

uint8_t alertTypeBit(const char* type) {
  for (const auto& t : TYPES)
    if (strcasecmp(type, t.name) == 0) return t.bit;
  return 0;
}

bool configSetRegions(const String& csv) {
  String ids[MAX_REGIONS];
  uint8_t n = 0;
  int start = 0;
  while (start <= (int)csv.length()) {
    int comma = csv.indexOf(',', start);
    String id = csv.substring(start, comma < 0 ? csv.length() : comma);
    id.trim();
    if (id.length()) {
      for (char c : id)
        if (!isDigit(c)) return false;
      if (n == MAX_REGIONS) return false;
      ids[n++] = id;
    }
    if (comma < 0) break;
    start = comma + 1;
  }
  if (n == 0) return false;
  for (uint8_t i = 0; i < MAX_REGIONS; i++) cfg.regionIds[i] = i < n ? ids[i] : String();
  cfg.regionCount = n;
  return true;
}

bool configSetTypes(const String& csv) {
  uint8_t mask = 0;
  int start = 0;
  while (start <= (int)csv.length()) {
    int comma = csv.indexOf(',', start);
    String name = csv.substring(start, comma < 0 ? csv.length() : comma);
    name.trim();
    if (name.length()) {
      uint8_t bit = alertTypeBit(name.c_str());
      if (!bit) return false;
      mask |= bit;
    }
    if (comma < 0) break;
    start = comma + 1;
  }
  if (!mask) return false;
  cfg.typeMask = mask;
  return true;
}

String configRegionsCsv() {
  String s;
  for (uint8_t i = 0; i < cfg.regionCount; i++) {
    if (i) s += ',';
    s += cfg.regionIds[i];
  }
  return s;
}

String configTypesCsv() {
  String s;
  for (const auto& t : TYPES) {
    if (!(cfg.typeMask & t.bit)) continue;
    if (s.length()) s += ',';
    s += t.name;
  }
  return s;
}

bool regionWatched(const char* id) {
  for (uint8_t i = 0; i < cfg.regionCount; i++)
    if (cfg.regionIds[i] == id) return true;
  return false;
}

void configLoad() {
  prefs.begin("relay", true);
  cfg.uaKey = prefs.getString("uaKey", DEFAULT_UA_KEY);
  cfg.aiuToken = prefs.getString("aiuTok", "");
  cfg.aiuRegion = prefs.getUShort("aiuReg", 0);
  cfg.pushHost = prefs.getString("pushHost", DEFAULT_PUSH_HOST);
  cfg.pushKey = prefs.getString("pushKey", DEFAULT_PUSH_KEY);
  cfg.otaPass = prefs.getString("otaPass", DEFAULT_OTA_PASS);
  String regions = prefs.getString("regions", DEFAULT_REGIONS);
  cfg.typeMask = prefs.getUChar("types", AT_AIR);
  cfg.pollFastS = prefs.getUShort("pollFast", 5);
  cfg.pollSlowS = prefs.getUShort("pollSlow", 20);
  cfg.failsafeS = prefs.getUShort("failsafe", 90);
  cfg.failsafeAlert = prefs.getBool("fsAlert", true);
  cfg.tlsVerify = prefs.getBool("tls", true);
  uint8_t schema = prefs.getUChar("schema", 0);
  prefs.end();
  if (!configSetRegions(regions)) configSetRegions(DEFAULT_REGIONS);
  if (schema < CONFIG_SCHEMA) {
    configSetRegions(DEFAULT_REGIONS);
    cfg.typeMask = AT_AIR;
    configSave();
    logEvent("налаштування оновлено: регіони %s, типи %s", configRegionsCsv().c_str(), configTypesCsv().c_str());
  }
}

void configSave() {
  prefs.begin("relay", false);
  prefs.putString("uaKey", cfg.uaKey);
  prefs.putString("aiuTok", cfg.aiuToken);
  prefs.putUShort("aiuReg", cfg.aiuRegion);
  prefs.putString("pushHost", cfg.pushHost);
  prefs.putString("pushKey", cfg.pushKey);
  prefs.putString("otaPass", cfg.otaPass);
  prefs.putString("regions", configRegionsCsv());
  prefs.putUChar("types", cfg.typeMask);
  prefs.putUShort("pollFast", cfg.pollFastS);
  prefs.putUShort("pollSlow", cfg.pollSlowS);
  prefs.putUShort("failsafe", cfg.failsafeS);
  prefs.putBool("fsAlert", cfg.failsafeAlert);
  prefs.putBool("tls", cfg.tlsVerify);
  prefs.putUChar("schema", CONFIG_SCHEMA);
  prefs.end();
}
