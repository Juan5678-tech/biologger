#pragma once
#include <stdint.h>
#include "config.h"
struct Sample {float x,y,z;};
struct BatteryReading {float volts; bool valid,calibrated,highRange;};
struct Fix {bool valid; double lat,lon; int64_t utc;};
struct Contact {uint32_t id; int8_t rssi; uint16_t hits;};
struct ContactList {uint32_t day; unsigned count; Contact items[cfg::MAX_CONTACTS];};
struct DailyReport {
    uint32_t version; uint64_t id; int64_t utc,positionUtc;
    Fix fix; float vedba,baseline,volts; uint32_t validBursts;
    bool batteryCalibrated,baselineReady;
    ContactList contacts;
};
// Rapport reçu d'un autre tag et conservé jusqu'à son envoi au serveur.
struct RelayedReport {uint32_t originId;DailyReport report;};
void hardwareInit();
bool imuInit();
bool readBurst(float &meanVedba);
BatteryReading readBattery();
bool rtcLoad();
bool setUtc(int64_t utc);
int64_t utcNow();
int64_t utcNowMs(); // 0 si l'heure est inconnue.
void lightSleepMs(uint32_t ms);
Fix acquireGps();
[[noreturn]] void deepSleepFor(uint64_t sleepUs);
void emergencySleep();
bool bleRunCycle(uint32_t id);
bool stationRecentlySeen();
void contactsSnapshot(uint32_t day,ContactList &out);
void contactsPurge(uint32_t beforeDay);
void bleStop();
bool networkConnect();
void networkDisconnect();
bool networkPost(const char *path,const char *body);
bool networkSyncTime();
