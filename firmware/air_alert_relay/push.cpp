#include <ArduinoJson.h>
#include <WebSocketsClient.h>

#include "app.h"

static constexpr uint32_t LIVE_WINDOW_MS = 45000;

static WebSocketsClient ws;
static bool started = false;
static volatile bool connected = false;
static volatile uint32_t lastMsgMs = 0;
static volatile int32_t latencyMs = -1;
static uint64_t lastAnnounceMs = 0;

uint64_t pushLastAnnounceMs() { return lastAnnounceMs; }

bool pushConnected() { return connected; }
bool pushLive() { return connected && lastMsgMs && millis() - lastMsgMs < LIVE_WINDOW_MS; }
int32_t pushLatencyMs() { return latencyMs; }

static void handleState(JsonDocument& doc) {
  bool alert = false;
  for (JsonPairConst kv : doc["a"].as<JsonObjectConst>()) {
    if (!regionWatched(kv.key().c_str())) continue;
    for (JsonVariantConst type : kv.value().as<JsonArrayConst>())
      if (alertTypeBit(type | "") & cfg.typeMask) alert = true;
  }

  bool hadData = sources[SRC_PUSH].hasData;
  bool changed = !hadData || sources[SRC_PUSH].alert != alert;
  sourceUpdate(SRC_PUSH, alert);
  if (!changed) return;
  uaRequestRefresh();

  uint64_t ts = doc["ts"] | 0ULL;
  uint64_t rx = doc["rx"] | 0ULL;
  const char* src = doc["src"] | "?";
  if (!hadData || !ts || !clockValid()) return;
  int64_t now = (int64_t)epochMs();
  int64_t total = now - (int64_t)ts;
  if (total < 0 || total > 600000) return;
  latencyMs = total;
  lastAnnounceMs = ts;
  if (strcmp(src, "poll") && rx) {
    const char* origin = !strcmp(src, "tg") ? "telegram" : "ukrainealarm";
    logEvent("[%s] оголошено %s, сервер %s, плата %s", src, clockMs(ts).c_str(), clockMs(rx).c_str(), clockMs(now).c_str());
    logEvent("[%s] затримка: %lld мс від оголошення (%s→сервер %lld мс, сервер→плата %lld мс)", src, total, origin,
             (int64_t)rx - (int64_t)ts, now - (int64_t)rx);
  } else {
    logEvent("зміну знайдено опитуванням о %s, плата %s (%lld мс)", clockMs(ts).c_str(), clockMs(now).c_str(), total);
  }
}

static void onEvent(WStype_t type, uint8_t* payload, size_t length) {
  switch (type) {
    case WStype_CONNECTED:
      connected = true;
      logEvent("push: підключено до %s", cfg.pushHost.c_str());
      break;
    case WStype_DISCONNECTED:
      if (connected) logEvent("push: з'єднання втрачено");
      connected = false;
      break;
    case WStype_TEXT: {
      JsonDocument doc;
      if (deserializeJson(doc, payload, length)) {
        sourceFail(SRC_PUSH, "незрозуміле повідомлення");
        break;
      }
      lastMsgMs = millis();
      const char* t = doc["t"] | "";
      if (!strcmp(t, "state"))
        handleState(doc);
      else if (!strcmp(t, "hb"))
        sourceTouch(SRC_PUSH);
      else if (!strcmp(t, "error"))
        sourceFail(SRC_PUSH, "сервер: %s", doc["msg"] | "?");
      break;
    }
    case WStype_ERROR:
      sourceFail(SRC_PUSH, "помилка WebSocket");
      break;
    default:
      break;
  }
}

void pushBegin() {
  bool enabled = cfg.pushHost.length() && cfg.pushKey.length() && cfg.regionCount;
  sources[SRC_PUSH].enabled = enabled;
  if (!enabled || started) return;
  String path = "/ws?key=" + cfg.pushKey + "&r=" + configRegionsCsv() + "&v=" FW_VERSION;
  if (cfg.tlsVerify)
    ws.beginSslWithCA(cfg.pushHost.c_str(), 443, path.c_str(), caRoots(), "");
  else
    ws.beginSSL(cfg.pushHost.c_str(), 443, path.c_str(), "", "");
  ws.onEvent(onEvent);
  ws.setReconnectInterval(2000);
  ws.enableHeartbeat(10000, 4000, 2);
  started = true;
}

void pushRestart() {
  latencyMs = -1;
  if (started) ws.disconnect();
  started = false;
  connected = false;
  lastMsgMs = 0;
  stateLock();
  sources[SRC_PUSH].hasData = false;
  stateUnlock();
  pushBegin();
}

void pushLoop() {
  if (!started) {
    if (netUp) pushBegin();
    return;
  }
  ws.loop();
}
