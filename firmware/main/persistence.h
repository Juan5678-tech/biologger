#pragma once
#include "platform.h"
#include "health.h"
struct AppState {
    uint32_t version;Health::State health;
    int64_t lastGpsDay,lastReportDay,lastWifiDay;Fix lastFix;
};
void storeInit();
bool stateLoad(AppState &state);
bool stateSave(const AppState &state);
bool dailySave(const DailyReport &record);
bool dailyGet(unsigned slot,DailyReport &record);
bool dailyRemove(unsigned slot);
bool relaySave(const RelayedReport &record);
bool relayGet(unsigned slot,RelayedReport &record);
bool relayRemove(unsigned slot);
