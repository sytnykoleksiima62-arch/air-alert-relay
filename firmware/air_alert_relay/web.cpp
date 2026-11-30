#include <ArduinoJson.h>
#include <ETH.h>
#include <Update.h>
#include <WebServer.h>

#include "app.h"

static WebServer server(80);

static String ago(uint32_t ms) {
  if (!ms) return "ніколи";
  return String((millis() - ms) / 1000) + " с тому";
}

static String htmlEscape(const String& s) {
  String out;
  out.reserve(s.length());
  for (char c : s) {
    switch (c) {
      case '<': out += "&lt;"; break;
      case '>': out += "&gt;"; break;
      case '&': out += "&amp;"; break;
      default: out += c;
    }
  }
  return out;
}

static String sourceSummary(Source s) {
  stateLock();
  SourceState st = sources[s];
  stateUnlock();
  if (!st.enabled) return "вимкнено";
  String out;
  if (st.hasData) out = st.alert ? (st.uncertain ? "тривога частково" : "ТРИВОГА") : "тривоги немає";
  else out = "немає даних";
  out += sourceFresh(s) ? ", актуально" : ", застаріло";
  out += ", дані " + ago(st.seenMs) + ", ok " + String(st.ok) + " / збоїв " + String(st.fail);
  if (st.error[0]) out += ", помилка: " + String(st.error);
  return out;
}

static void handleRoot() {
  bool alert = alertActive();
  String html;
  html.reserve(4096);
  html += F("<!doctype html><html lang='uk'><head><meta charset='utf-8'>"
            "<meta name='viewport' content='width=device-width,initial-scale=1'>"
            "<meta http-equiv='refresh' content='5'><title>Реле тривоги</title><style>"
            "body{font-family:system-ui,sans-serif;margin:16px;background:#101214;color:#e8e8e8}"
            "h1{margin:0 0 12px}.on{color:#ff5b5b}.off{color:#58d27c}"
            "table{border-collapse:collapse;width:100%;max-width:820px}"
            "td{padding:6px 8px;border-bottom:1px solid #2a2e33;vertical-align:top}"
            "td:first-child{color:#9aa3ad;white-space:nowrap}</style></head><body>");
  html += alert ? F("<h1 class='on'>ТРИВОГА</h1>") : F("<h1 class='off'>Тривоги немає</h1>");
  html += F("<table>");
  auto row = [&](const char* k, const String& v) {
    html += "<tr><td>";
    html += k;
    html += "</td><td>";
    html += htmlEscape(v);
    html += "</td></tr>";
  };
  row("Вихід 24 В", outputActive() ? (testRemainingS() ? "увімкнено (тест)" : "увімкнено") : "вимкнено");
  row("Рішення", decisionReason());
  row("Регіони", configRegionsCsv());
  row("Типи тривог", configTypesCsv());
  row("Push", sourceSummary(SRC_PUSH));
  int32_t lat = pushLatencyMs();
  row("Затримка push", lat < 0 ? String("ще не вимірювалась") : String(lat) + " мс від сервера до плати");
  row("ukrainealarm", sourceSummary(SRC_UA) + ", lastActionIndex " + String(uaLastIndex()));
  row("alerts.in.ua", sourceSummary(SRC_AIU));
  row("Мережа", netUp ? "Ethernet " + ETH.localIP().toString() : String("немає"));
  row("Прошивка", String(FW_VERSION) + ", працює " + String(millis() / 1000) + " с, вільно " + String(ESP.getFreeHeap()) + " Б");
  html += F("</table><form method='post' action='/test' style='margin:16px 0'>"
            "<button name='s' value='5' style='padding:10px 18px;font-size:16px'>Тест виходу 5 с</button> "
            "<button name='s' value='0' style='padding:10px 18px;font-size:16px'>Скасувати тест</button>"
            "</form><h3>Події</h3><table>");
  for (size_t i = 0; i < eventCount(); i++) {
    html += "<tr><td>";
    html += htmlEscape(eventAt(i));
    html += "</td></tr>";
  }
  html += F("</table></body></html>");
  server.send(200, "text/html; charset=utf-8", html);
}

static void handleJson() {
  JsonDocument doc;
  doc["alert"] = alertActive();
  doc["output"] = outputActive();
  doc["reason"] = decisionReason();
  doc["regions"] = configRegionsCsv();
  doc["types"] = configTypesCsv();
  doc["pushLatencyMs"] = pushLatencyMs();
  doc["uptimeS"] = millis() / 1000;
  doc["heap"] = ESP.getFreeHeap();
  stateLock();
  for (uint8_t i = 0; i < SRC_COUNT; i++) {
    JsonObject o = doc["sources"][sources[i].name].to<JsonObject>();
    o["enabled"] = sources[i].enabled;
    o["alert"] = sources[i].alert;
    o["uncertain"] = sources[i].uncertain;
    o["ageMs"] = sources[i].seenMs ? (int32_t)(millis() - sources[i].seenMs) : -1;
    o["ok"] = sources[i].ok;
    o["fail"] = sources[i].fail;
    o["error"] = sources[i].error;
  }
  stateUnlock();
  String body;
  serializeJson(doc, body);
  server.send(200, "application/json", body);
}

static bool updateAuthorized = false;

static void handleUpdateDone() {
  if (!updateAuthorized) return;
  bool ok = !Update.hasError();
  server.send(ok ? 200 : 500, "text/plain", ok ? "ok, restarting\n" : String("failed: ") + Update.errorString() + "\n");
  if (ok) {
    logEvent("оновлення прошивки завершено, перезапуск");
    delay(300);
    ESP.restart();
  }
}

static void handleUpdateUpload() {
  HTTPUpload& up = server.upload();
  if (up.status == UPLOAD_FILE_START) {
    updateAuthorized = cfg.otaPass.length() && server.authenticate("admin", cfg.otaPass.c_str());
    if (!updateAuthorized) {
      server.requestAuthentication();
      return;
    }
    logEvent("оновлення прошивки: %s", up.filename.c_str());
    Update.begin(UPDATE_SIZE_UNKNOWN, U_FLASH);
  } else if (!updateAuthorized) {
    return;
  } else if (up.status == UPLOAD_FILE_WRITE) {
    if (Update.write(up.buf, up.currentSize) != up.currentSize) Update.abort();
  } else if (up.status == UPLOAD_FILE_END) {
    Update.end(true);
  } else if (up.status == UPLOAD_FILE_ABORTED) {
    Update.abort();
  }
}

static void handleTest() {
  if (cfg.otaPass.isEmpty()) return server.send(403, "text/plain; charset=utf-8", "спершу задайте пароль: ota <пароль>\n");
  if (!server.authenticate("admin", cfg.otaPass.c_str())) return server.requestAuthentication();
  long sec = server.arg("s").toInt();
  if (sec < 0 || sec > 60) return server.send(400, "text/plain", "0..60\n");
  testOutput(sec);
  server.sendHeader("Location", "/");
  server.send(303);
}

void webBegin() {
  server.on("/", handleRoot);
  server.on("/test", HTTP_POST, handleTest);
  server.on("/status.json", handleJson);
  server.on("/update", HTTP_POST, handleUpdateDone, handleUpdateUpload);
  server.onNotFound([] { server.send(404, "text/plain", "not found"); });
  server.begin();
}

void webLoop() { server.handleClient(); }
