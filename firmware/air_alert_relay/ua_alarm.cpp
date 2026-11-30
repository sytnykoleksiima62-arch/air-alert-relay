#include <ArduinoJson.h>
#include <HTTPClient.h>

#include "app.h"

static constexpr const char* HOST = "api.ukrainealarm.com";
static constexpr uint32_t FULL_REFRESH_MS = 120000;

static NetworkClientSecure tls;
static HTTPClient http;
static bool tlsReady = false;
static bool tlsVerifyApplied = false;
static int32_t lastIndex = -1;
static uint32_t lastPollMs = 0;
static uint32_t lastFullMs = 0;
static volatile bool refreshRequested = false;
static uint32_t backoffUntilMs = 0;
static uint32_t backoffMs = 0;

static void applyBackoff(int code) {
  if (code != 429 && code >= 0 && code < 500) return;
  uint32_t retryAfter = code == 429 ? http.header("Retry-After").toInt() * 1000UL : 0;
  backoffMs = backoffMs ? min<uint32_t>(backoffMs * 2, 120000) : 10000;
  uint32_t wait = max(backoffMs, min<uint32_t>(retryAfter, 300000));
  backoffUntilMs = millis() + wait;
}

void uaRequestRefresh() { refreshRequested = true; }
int32_t uaLastIndex() { return lastIndex; }

static String idOf(JsonVariantConst v) {
  if (v.is<const char*>()) return v.as<const char*>();
  if (v.is<long>()) return String(v.as<long>());
  return String();
}

static int get(const String& path, String& body) {
  if (!tlsReady || tlsVerifyApplied != cfg.tlsVerify) {
    http.end();
    tls.stop();
    tlsApply(tls);
    tlsReady = true;
    tlsVerifyApplied = cfg.tlsVerify;
  }
  http.setReuse(true);
  http.setConnectTimeout(4000);
  http.setTimeout(5000);
  if (!http.begin(tls, HOST, 443, path, true)) return -1;
  http.setUserAgent("AlertRelay/" FW_VERSION);
  http.addHeader("Accept", "application/json");
  http.addHeader("Authorization", cfg.uaKey);
  static const char* keep[] = {"Retry-After"};
  http.collectHeaders(keep, 1);
  int code = http.GET();
  if (code == HTTP_CODE_OK) {
    body = http.getString();
    backoffMs = 0;
  } else {
    applyBackoff(code);
  }
  http.end();
  if (code < 0) tls.stop();
  return code;
}

static bool fetchIndex(int32_t& idx) {
  String body;
  int code = get("/api/v3/alerts/status", body);
  if (code != HTTP_CODE_OK) {
    if (code == 401)
      sourceFail(SRC_UA, "невірний ключ API");
    else if (code == 429)
      sourceFail(SRC_UA, "ліміт запитів ключа (429), пауза %lu с", backoffMs / 1000);
    else
      sourceFail(SRC_UA, "status: HTTP %d", code);
    return false;
  }
  JsonDocument doc;
  if (deserializeJson(doc, body)) {
    sourceFail(SRC_UA, "status: незрозуміла відповідь");
    return false;
  }
  idx = doc["lastActionIndex"] | -1;
  return idx >= 0;
}

static bool fetchAlerts(bool& alert) {
  JsonDocument filter;
  filter[0]["regionId"] = true;
  filter[0]["activeAlerts"][0]["regionId"] = true;
  filter[0]["activeAlerts"][0]["type"] = true;

  alert = false;
  for (uint8_t i = 0; i < cfg.regionCount; i++) {
    String body;
    int code = get("/api/v3/alerts/" + cfg.regionIds[i], body);
    if (code != HTTP_CODE_OK) {
      sourceFail(SRC_UA, "alerts/%s: HTTP %d", cfg.regionIds[i].c_str(), code);
      return false;
    }
    JsonDocument doc;
    if (deserializeJson(doc, body, DeserializationOption::Filter(filter))) {
      sourceFail(SRC_UA, "alerts/%s: незрозуміла відповідь", cfg.regionIds[i].c_str());
      return false;
    }
    for (JsonObjectConst region : doc.as<JsonArrayConst>()) {
      String parent = idOf(region["regionId"]);
      for (JsonObjectConst a : region["activeAlerts"].as<JsonArrayConst>()) {
        String id = idOf(a["regionId"]);
        if (id.isEmpty()) id = parent;
        if (regionWatched(id.c_str()) && (alertTypeBit(a["type"] | "") & cfg.typeMask)) alert = true;
      }
    }
  }
  return true;
}

void uaPoll(bool live) {
  bool enabled = cfg.uaKey.length() && cfg.regionCount;
  sources[SRC_UA].enabled = enabled;
  if (!enabled || !netUp) return;

  uint32_t interval = (live ? cfg.pollSlowS : cfg.pollFastS) * 1000UL;
  if (backoffUntilMs && (int32_t)(backoffUntilMs - millis()) > 0) return;
  backoffUntilMs = 0;
  bool forced = refreshRequested;
  if (!forced && millis() - lastPollMs < interval) return;
  refreshRequested = false;
  lastPollMs = millis();

  int32_t idx;
  if (!fetchIndex(idx)) return;
  bool needFull = forced || idx != lastIndex || !sources[SRC_UA].hasData || millis() - lastFullMs > FULL_REFRESH_MS;
  if (!needFull) {
    sourceTouch(SRC_UA);
    return;
  }
  bool alert;
  if (!fetchAlerts(alert)) return;
  lastIndex = idx;
  lastFullMs = millis();
  sourceUpdate(SRC_UA, alert);
}
