#include <HTTPClient.h>

#include "app.h"

static constexpr uint32_t POLL_MS = 15000;

static NetworkClientSecure tls;
static HTTPClient http;
static bool tlsReady = false;
static bool tlsVerifyApplied = false;
static uint32_t lastPollMs = 0;

void aiuPoll() {
  bool enabled = cfg.aiuToken.length() && cfg.aiuRegion;
  sources[SRC_AIU].enabled = enabled;
  if (!enabled || !netUp) return;
  if (lastPollMs && millis() - lastPollMs < POLL_MS) return;
  lastPollMs = millis();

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
  String path = "/v2/iot/active_air_raid_alerts/" + String(cfg.aiuRegion) + ".json";
  if (!http.begin(tls, "api.alerts.in.ua", 443, path, true)) return;
  http.setUserAgent("AlertRelay/" FW_VERSION);
  http.addHeader("Authorization", "Bearer " + cfg.aiuToken);
  int code = http.GET();
  String body = code == HTTP_CODE_OK ? http.getString() : String();
  http.end();
  if (code < 0) tls.stop();

  if (code != HTTP_CODE_OK) {
    sourceFail(SRC_AIU, code == 401 ? "невірний токен" : code == 429 ? "перевищено ліміт запитів" : "HTTP %d", code);
    return;
  }
  if (body.indexOf('A') >= 0)
    sourceUpdate(SRC_AIU, true);
  else if (body.indexOf('P') >= 0)
    sourceUpdate(SRC_AIU, true, true);
  else if (body.indexOf('N') >= 0)
    sourceUpdate(SRC_AIU, false);
  else
    sourceFail(SRC_AIU, "незрозуміла відповідь");
}
