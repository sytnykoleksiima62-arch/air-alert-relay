#include <ETH.h>

#include "app.h"

static String line;

static void printStatus() {
  logLine("прошивка %s, працює %lu с, вільно %u Б", FW_VERSION, millis() / 1000, ESP.getFreeHeap());
  logLine("тривога: %s, вихід: %s", alertActive() ? "так" : "ні", outputActive() ? "увімкнено" : "вимкнено");
  logLine("рішення: %s", decisionReason().c_str());
  logLine("регіони: %s, типи: %s", configRegionsCsv().c_str(), configTypesCsv().c_str());
  logLine("мережа: %s", netUp ? ETH.localIP().toString().c_str() : "немає");
  stateLock();
  for (uint8_t i = 0; i < SRC_COUNT; i++) {
    const SourceState& s = sources[i];
    logLine("%-13s %s, %s, дані %ld мс тому, ok %lu, збоїв %lu%s%s", s.name, s.enabled ? "увімк" : "вимк",
            s.hasData ? (s.alert ? "тривога" : "немає") : "немає даних", s.seenMs ? (long)(millis() - s.seenMs) : -1L,
            (unsigned long)s.ok, (unsigned long)s.fail, s.error[0] ? ", " : "", s.error);
  }
  stateUnlock();
  logLine("push: %s, затримка %ld мс", pushLive() ? "живий" : pushConnected() ? "підключено, без даних" : "немає",
          (long)pushLatencyMs());
  logLine("опитування: %u с (push немає) / %u с (push є), аварійний режим через %u с: %s", cfg.pollFastS, cfg.pollSlowS,
          cfg.failsafeS, cfg.failsafeAlert ? "вмикати вихід" : "тримати стан");
  logLine("TLS перевірка: %s", cfg.tlsVerify ? "так" : "ні");
}

static void printHelp() {
  logLine("status");
  logLine("regions <id,id,...>          перший id - область, далі район/громада");
  logLine("types <AIR,ARTILLERY,...>    AIR AIR_YELLOW ARTILLERY URBAN_FIGHTS CHEMICAL NUCLEAR INFO");
  logLine("uakey <ключ> | uakey off");
  logLine("push <хост> <ключ> | push off");
  logLine("aiu <токен> <uid> | aiu off");
  logLine("poll <без push, с> <з push, с>");
  logLine("failsafe <с> alert|hold");
  logLine("tls on|off");
  logLine("ota <пароль> | ota off");
  logLine("test <с> | test off");
  logLine("restart");
}

static String nextArg(String& rest) {
  rest.trim();
  int sp = rest.indexOf(' ');
  String arg = sp < 0 ? rest : rest.substring(0, sp);
  rest = sp < 0 ? String() : rest.substring(sp + 1);
  return arg;
}

static void execute(String cmdline) {
  String rest = cmdline;
  String cmd = nextArg(rest);
  cmd.toLowerCase();

  if (cmd == "status") {
    printStatus();
  } else if (cmd == "help" || cmd == "?") {
    printHelp();
  } else if (cmd == "regions") {
    if (!configSetRegions(rest)) return logLine("формат: regions 24,1032");
    configSave();
    pushRestart();
    uaRequestRefresh();
    logEvent("регіони: %s", configRegionsCsv().c_str());
  } else if (cmd == "types") {
    if (!configSetTypes(rest)) return logLine("формат: types AIR,ARTILLERY");
    configSave();
    uaRequestRefresh();
    logEvent("типи тривог: %s", configTypesCsv().c_str());
  } else if (cmd == "uakey") {
    String key = nextArg(rest);
    if (key.isEmpty()) return logLine("формат: uakey <ключ> | uakey off");
    cfg.uaKey = key == "off" ? String() : key;
    configSave();
    uaRequestRefresh();
    logEvent("ключ ukrainealarm %s", cfg.uaKey.length() ? "змінено" : "видалено");
  } else if (cmd == "push") {
    String host = nextArg(rest);
    String key = nextArg(rest);
    if (host == "off") {
      cfg.pushHost = cfg.pushKey = String();
    } else if (host.isEmpty() || key.isEmpty()) {
      return logLine("формат: push <хост> <ключ> | push off");
    } else {
      cfg.pushHost = host;
      cfg.pushKey = key;
    }
    configSave();
    pushRestart();
    logEvent("push: %s", cfg.pushHost.length() ? cfg.pushHost.c_str() : "вимкнено");
  } else if (cmd == "aiu") {
    String token = nextArg(rest);
    if (token == "off") {
      cfg.aiuToken = String();
      cfg.aiuRegion = 0;
    } else {
      long uid = nextArg(rest).toInt();
      if (token.isEmpty() || uid <= 0) return logLine("формат: aiu <токен> <uid> | aiu off");
      cfg.aiuToken = token;
      cfg.aiuRegion = uid;
    }
    configSave();
    logEvent("alerts.in.ua: %s", cfg.aiuRegion ? "увімкнено" : "вимкнено");
  } else if (cmd == "poll") {
    long fast = nextArg(rest).toInt();
    long slow = nextArg(rest).toInt();
    if (fast < 2 || fast > 300 || slow < fast || slow > 600) return logLine("формат: poll 5 20 (2..300 с)");
    cfg.pollFastS = fast;
    cfg.pollSlowS = slow;
    configSave();
    logEvent("опитування %ld / %ld с", fast, slow);
  } else if (cmd == "failsafe") {
    long sec = nextArg(rest).toInt();
    String mode = nextArg(rest);
    if (sec < 10 || sec > 3600 || (mode != "alert" && mode != "hold")) return logLine("формат: failsafe 90 alert|hold");
    cfg.failsafeS = sec;
    cfg.failsafeAlert = mode == "alert";
    configSave();
    logEvent("аварійний режим через %ld с: %s", sec, cfg.failsafeAlert ? "вмикати вихід" : "тримати стан");
  } else if (cmd == "tls") {
    String v = nextArg(rest);
    if (v != "on" && v != "off") return logLine("формат: tls on|off");
    cfg.tlsVerify = v == "on";
    configSave();
    pushRestart();
    logEvent("перевірка TLS %s", cfg.tlsVerify ? "увімкнена" : "ВИМКНЕНА");
  } else if (cmd == "ota") {
    String pass = nextArg(rest);
    if (pass.isEmpty()) return logLine("формат: ota <пароль> | ota off");
    cfg.otaPass = pass == "off" ? String() : pass;
    configSave();
    logEvent("оновлення через /update %s", cfg.otaPass.length() ? "увімкнено" : "вимкнено");
  } else if (cmd == "test") {
    String v = nextArg(rest);
    if (v == "off") return testOutput(0);
    long sec = v.toInt();
    if (sec < 1 || sec > 600) return logLine("формат: test 10 | test off");
    testOutput(sec);
  } else if (cmd == "restart") {
    logEvent("перезапуск з консолі");
    delay(200);
    ESP.restart();
  } else if (cmd.length()) {
    logLine("невідома команда '%s', help - список", cmd.c_str());
  }
}

void consoleLoop() {
  while (Serial.available()) {
    char c = Serial.read();
    if (c == '\r' || c == '\n') {
      if (line.length()) execute(line);
      line = String();
    } else if (line.length() < 200) {
      line += c;
    }
  }
}
