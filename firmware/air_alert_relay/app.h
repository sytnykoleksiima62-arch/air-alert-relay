#pragma once

#include <Arduino.h>
#include <NetworkClientSecure.h>

#define FW_VERSION "3.0.8"
#define CONFIG_SCHEMA 2

constexpr uint8_t PIN_RELAY = 4;
constexpr uint8_t PIN_LED_NET = 2;
constexpr uint8_t PIN_LED_PUSH = 15;
constexpr size_t MAX_REGIONS = 6;

enum Source : uint8_t { SRC_PUSH, SRC_UA, SRC_AIU, SRC_COUNT };

enum AlertType : uint8_t {
  AT_AIR = 1 << 0,
  AT_ARTILLERY = 1 << 1,
  AT_URBAN_FIGHTS = 1 << 2,
  AT_CHEMICAL = 1 << 3,
  AT_NUCLEAR = 1 << 4,
  AT_INFO = 1 << 5,
  AT_AIR_YELLOW = 1 << 6,
};

struct SourceState {
  const char* name;
  bool enabled;
  bool hasData;
  bool alert;
  bool uncertain;
  uint32_t seenMs;
  uint32_t changedMs;
  uint32_t ok;
  uint32_t fail;
  char error[64];
};

struct Config {
  String uaKey;
  String aiuToken;
  uint16_t aiuRegion = 0;
  String pushHost;
  String pushKey;
  String otaPass;
  String hostname = "alert-relay";
  String regionIds[MAX_REGIONS];
  uint8_t regionCount = 0;
  uint8_t typeMask = AT_AIR;
  uint16_t pollFastS = 5;
  uint16_t pollSlowS = 20;
  uint16_t failsafeS = 90;
  bool failsafeAlert = true;
  bool tlsVerify = true;
};

extern Config cfg;
extern SourceState sources[SRC_COUNT];
extern volatile bool netUp;

void configLoad();
void configSave();
bool configSetRegions(const String& csv);
bool configSetTypes(const String& csv);
String configRegionsCsv();
String configTypesCsv();
bool regionWatched(const char* id);
uint8_t alertTypeBit(const char* type);

void stateLock();
void stateUnlock();
void sourceUpdate(Source s, bool alert, bool uncertain = false);
void sourceTouch(Source s);
void sourceFail(Source s, const char* fmt, ...);
bool sourceFresh(Source s);
uint32_t sourceFreshWindowMs(Source s);

void logEvent(const char* fmt, ...);
void logLine(const char* fmt, ...);
size_t eventCount();
String eventAt(size_t newestFirstIndex);
String timestamp();
String clockMs(uint64_t epochMillis);
bool clockValid();
uint64_t epochMs();

const char* caRoots();
void tlsApply(NetworkClientSecure& client);

void uaPoll(bool pushLive);
void uaRequestRefresh();
int32_t uaLastIndex();

void aiuPoll();

void pushBegin();
void pushRestart();
void pushLoop();
bool pushLive();
bool pushConnected();
int32_t pushLatencyMs();
uint64_t pushLastAnnounceMs();

void webBegin();
void webLoop();

void consoleLoop();

bool alertActive();
bool outputActive();
const String& decisionReason();
void testOutput(uint32_t seconds);
uint32_t testRemainingS();
