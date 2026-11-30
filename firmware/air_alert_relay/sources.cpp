#include <stdarg.h>

#include "app.h"

SourceState sources[SRC_COUNT] = {
    {"push"},
    {"ukrainealarm"},
    {"alerts.in.ua"},
};

static SemaphoreHandle_t mutex = xSemaphoreCreateRecursiveMutex();

void stateLock() { xSemaphoreTakeRecursive(mutex, portMAX_DELAY); }
void stateUnlock() { xSemaphoreGiveRecursive(mutex); }

void sourceUpdate(Source s, bool alert, bool uncertain) {
  stateLock();
  SourceState& st = sources[s];
  bool changed = !st.hasData || st.alert != alert || st.uncertain != uncertain;
  uint32_t now = millis();
  st.hasData = true;
  st.alert = alert;
  st.uncertain = uncertain;
  st.seenMs = now;
  st.ok++;
  st.error[0] = 0;
  if (changed) st.changedMs = now;
  stateUnlock();
  if (changed) logEvent("%s: %s", st.name, alert ? (uncertain ? "тривога частково в області" : "тривога") : "тривоги немає");
}

void sourceTouch(Source s) {
  stateLock();
  sources[s].seenMs = millis();
  sources[s].ok++;
  sources[s].error[0] = 0;
  stateUnlock();
}

void sourceFail(Source s, const char* fmt, ...) {
  char buf[sizeof(SourceState::error)];
  va_list args;
  va_start(args, fmt);
  vsnprintf(buf, sizeof(buf), fmt, args);
  va_end(args);
  stateLock();
  bool repeated = strcmp(sources[s].error, buf) == 0;
  strlcpy(sources[s].error, buf, sizeof(buf));
  sources[s].fail++;
  stateUnlock();
  if (!repeated) logEvent("%s: %s", sources[s].name, buf);
}

uint32_t sourceFreshWindowMs(Source s) {
  switch (s) {
    case SRC_PUSH:
      return 45000;
    case SRC_UA:
      return (pushLive() ? cfg.pollSlowS : cfg.pollFastS) * 2000UL + 15000;
    case SRC_AIU:
      return 60000;
    default:
      return 0;
  }
}

bool sourceFresh(Source s) {
  stateLock();
  bool fresh = sources[s].enabled && sources[s].hasData && millis() - sources[s].seenMs < sourceFreshWindowMs(s);
  stateUnlock();
  return fresh;
}
