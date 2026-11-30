#include <stdarg.h>
#include <sys/time.h>
#include <time.h>

#include "app.h"

static constexpr size_t EVENT_CAP = 32;

static String events[EVENT_CAP];
static size_t eventHead = 0;
static size_t eventSize = 0;
static SemaphoreHandle_t logMutex = xSemaphoreCreateRecursiveMutex();

bool clockValid() { return time(nullptr) > 1700000000; }

uint64_t epochMs() {
  timeval tv;
  gettimeofday(&tv, nullptr);
  return (uint64_t)tv.tv_sec * 1000ULL + tv.tv_usec / 1000;
}

String timestamp() {
  char buf[24];
  if (clockValid()) {
    time_t now = time(nullptr);
    tm t;
    localtime_r(&now, &t);
    strftime(buf, sizeof(buf), "%d.%m %H:%M:%S", &t);
  } else {
    snprintf(buf, sizeof(buf), "+%lus", (unsigned long)(millis() / 1000));
  }
  return buf;
}

String clockMs(uint64_t epochMillis) {
  time_t sec = epochMillis / 1000;
  tm t;
  localtime_r(&sec, &t);
  char buf[16];
  snprintf(buf, sizeof(buf), "%02d:%02d:%02d.%03u", t.tm_hour, t.tm_min, t.tm_sec, (unsigned)(epochMillis % 1000));
  return buf;
}

static String vformat(const char* fmt, va_list args) {
  char buf[200];
  vsnprintf(buf, sizeof(buf), fmt, args);
  return buf;
}

void logLine(const char* fmt, ...) {
  va_list args;
  va_start(args, fmt);
  String msg = vformat(fmt, args);
  va_end(args);
  xSemaphoreTakeRecursive(logMutex, portMAX_DELAY);
  Serial.printf("[%s] %s\n", timestamp().c_str(), msg.c_str());
  xSemaphoreGiveRecursive(logMutex);
}

void logEvent(const char* fmt, ...) {
  va_list args;
  va_start(args, fmt);
  String msg = vformat(fmt, args);
  va_end(args);
  xSemaphoreTakeRecursive(logMutex, portMAX_DELAY);
  String line = timestamp() + "  " + msg;
  Serial.println(line);
  events[eventHead] = line;
  eventHead = (eventHead + 1) % EVENT_CAP;
  if (eventSize < EVENT_CAP) eventSize++;
  xSemaphoreGiveRecursive(logMutex);
}

size_t eventCount() { return eventSize; }

String eventAt(size_t i) {
  xSemaphoreTakeRecursive(logMutex, portMAX_DELAY);
  String s = i < eventSize ? events[(eventHead + EVENT_CAP - 1 - i) % EVENT_CAP] : String();
  xSemaphoreGiveRecursive(logMutex);
  return s;
}
