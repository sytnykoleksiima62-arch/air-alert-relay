#include <ESPmDNS.h>
#include <ETH.h>
#include <Preferences.h>
#include <esp_task_wdt.h>

#include "app.h"

static constexpr int ETH_ADDR = 1;
static constexpr int ETH_MDC = 23;
static constexpr int ETH_MDIO = 18;
static constexpr int ETH_POWER = 16;
static constexpr uint32_t WDT_TIMEOUT_MS = 30000;

volatile bool netUp = false;

static volatile bool netChanged = false;
static Preferences statePrefs;
static bool alertState = false;
static bool relayOn = false;
static uint32_t lastFreshMs = 0;
static uint32_t testUntilMs = 0;
static String reason = "старт";
static bool mdnsStarted = false;

bool alertActive() { return alertState; }
bool outputActive() { return relayOn; }
const String& decisionReason() { return reason; }

uint32_t testRemainingS() {
  if (!testUntilMs) return 0;
  int32_t left = (int32_t)(testUntilMs - millis());
  return left > 0 ? (left + 999) / 1000 : 0;
}

void testOutput(uint32_t seconds) {
  testUntilMs = seconds ? millis() + seconds * 1000 : 0;
  if (seconds)
    logEvent("тест виходу %lu с", (unsigned long)seconds);
  else
    logEvent("тест скасовано");
}

static void writeRelay(bool on, bool byTest) {
  if (on == relayOn) return;
  relayOn = on;
  digitalWrite(PIN_RELAY, on ? HIGH : LOW);
  if (byTest || !clockValid()) return;
  uint64_t now = epochMs();
  uint64_t announced = pushLastAnnounceMs();
  if (announced && now >= announced && now - announced < 600000)
    logEvent("реле %s о %s, від оголошення %llu мс", on ? "УВІМКНЕНО" : "вимкнено", clockMs(now).c_str(),
             (unsigned long long)(now - announced));
  else
    logEvent("реле %s о %s", on ? "УВІМКНЕНО" : "вимкнено", clockMs(now).c_str());
}

static void onNetEvent(arduino_event_id_t event) {
  switch (event) {
    case ARDUINO_EVENT_ETH_START:
      ETH.setHostname(cfg.hostname.c_str());
      break;
    case ARDUINO_EVENT_ETH_GOT_IP:
      netUp = true;
      netChanged = true;
      break;
    case ARDUINO_EVENT_ETH_LOST_IP:
    case ARDUINO_EVENT_ETH_DISCONNECTED:
    case ARDUINO_EVENT_ETH_STOP:
      netUp = false;
      netChanged = true;
      break;
    default:
      break;
  }
}

static void handleNetChange() {
  if (!netChanged) return;
  netChanged = false;
  if (!netUp) {
    logEvent("ethernet: немає зв'язку");
    return;
  }
  logEvent("ethernet: %s", ETH.localIP().toString().c_str());
  if (!mdnsStarted && MDNS.begin(cfg.hostname.c_str())) {
    MDNS.addService("http", "tcp", 80);
    mdnsStarted = true;
  }
  uaRequestRefresh();
}

static void evaluate() {
  uint32_t now = millis();
  bool anyFresh = false;
  bool definite = false;
  bool alert = false;
  bool uncertainAlert = false;
  String by;

  for (uint8_t i = 0; i < SRC_COUNT; i++) {
    Source s = (Source)i;
    if (!sourceFresh(s)) continue;
    stateLock();
    bool a = sources[i].alert;
    bool u = sources[i].uncertain;
    stateUnlock();
    anyFresh = true;
    if (u) {
      uncertainAlert |= a;
      continue;
    }
    definite = true;
    if (a) {
      alert = true;
      if (by.length()) by += ", ";
      by += sources[i].name;
    }
  }
  if (!definite && uncertainAlert) {
    alert = true;
    by = "alerts.in.ua (частково в області)";
  }

  bool decided = alertState;
  if (anyFresh) {
    lastFreshMs = now;
    decided = alert;
    reason = alert ? "тривога: " + by : String("тривоги немає за всіма джерелами");
  } else if (now - lastFreshMs < cfg.failsafeS * 1000UL) {
    reason = "немає свіжих даних " + String((now - lastFreshMs) / 1000) + " с, тримаю стан";
  } else {
    if (cfg.failsafeAlert) decided = true;
    reason = "немає даних " + String((now - lastFreshMs) / 1000) + " с: аварійний режим";
  }

  if (decided != alertState) {
    alertState = decided;
    statePrefs.putBool("alert", decided);
    logEvent("%s (%s)", decided ? "ТРИВОГА: вихід 24 В увімкнено" : "ВІДБІЙ: вихід 24 В вимкнено", reason.c_str());
  }

  if (testUntilMs && (int32_t)(testUntilMs - now) <= 0) {
    testUntilMs = 0;
    logEvent("тест завершено");
  }
  writeRelay(alertState || testUntilMs, testUntilMs != 0);

  bool blink = (now / 500) & 1;
  digitalWrite(PIN_LED_NET, !netUp ? LOW : anyFresh ? HIGH : blink);
  digitalWrite(PIN_LED_PUSH, pushLive() ? HIGH : pushConnected() ? blink : LOW);
}

static void pollTask(void*) {
  esp_task_wdt_add(nullptr);
  for (;;) {
    esp_task_wdt_reset();
    uaPoll(pushLive());
    aiuPoll();
    vTaskDelay(pdMS_TO_TICKS(50));
  }
}

void setup() {
  pinMode(PIN_RELAY, OUTPUT);
  pinMode(PIN_LED_NET, OUTPUT);
  pinMode(PIN_LED_PUSH, OUTPUT);
  digitalWrite(PIN_LED_NET, LOW);
  digitalWrite(PIN_LED_PUSH, LOW);

  statePrefs.begin("state", false);
  alertState = statePrefs.getBool("alert", false);
  digitalWrite(PIN_RELAY, alertState ? HIGH : LOW);
  relayOn = alertState;

  Serial.begin(115200);
  configLoad();
  logEvent("=== реле тривоги %s ===%s", FW_VERSION, alertState ? " тривогу відновлено після рестарту" : "");
  logLine("регіони %s, типи %s, help - команди", configRegionsCsv().c_str(), configTypesCsv().c_str());

  esp_task_wdt_config_t wdt = {.timeout_ms = WDT_TIMEOUT_MS, .idle_core_mask = 0, .trigger_panic = true};
  esp_task_wdt_reconfigure(&wdt);
  esp_task_wdt_add(nullptr);

  configTzTime("EET-2EEST,M3.5.0/3,M10.5.0/4", "time.google.com", "pool.ntp.org");
  Network.onEvent(onNetEvent);
  ETH.begin(ETH_PHY_LAN8720, ETH_ADDR, ETH_MDC, ETH_MDIO, ETH_POWER, ETH_CLOCK_GPIO0_IN);

  webBegin();
  lastFreshMs = millis();
  xTaskCreatePinnedToCore(pollTask, "poll", 12288, nullptr, 1, nullptr, 1);
}

void loop() {
  esp_task_wdt_reset();
  handleNetChange();
  pushLoop();
  evaluate();
  consoleLoop();
  webLoop();
  delay(2);
}
