#include "leds.h"
#include "esp_rom_sys.h"
#include "platform.h"
#include "health.h"
#include "persistence.h"
#include "esp_err.h"
#include "esp_timer.h"
#include "esp_mac.h"
#include "esp_log.h"
#include "esp_attr.h"
#include "esp_sleep.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "cJSON.h"

#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>

static Health health;
// Deep-sleep redémarre le CPU mais conserve la RTC RAM; éviter une écriture NVS à chaque rafale.
RTC_DATA_ATTR static AppState app{};
RTC_DATA_ATTR static int64_t lastSavedHour=-1;
RTC_DATA_ATTR static uint64_t lastEvent=0;
RTC_DATA_ATTR static uint8_t bootstrapWakeCount=0;
RTC_DATA_ATTR static uint8_t alertRetryCycles=0;
RTC_DATA_ATTR static bool rfAllowedState=false,batteryStateInitialized=false;
// Reveils sans heure UTC : compteur pour espacer les creneaux BLE non synchronises.
RTC_DATA_ATTR static uint32_t unsyncedWakes=0;
static char tagId[24]{};
static uint32_t tagIdNumeric=0;

// Messages independants du filtrage ESP_LOGI.
// Les flottants sont formates par vsnprintf, pas par esp_rom_printf.
static void trace(const char *format, ...)
{
    char text[256];
    va_list args;
    va_start(args, format);
    vsnprintf(text, sizeof(text), format, args);
    va_end(args);

    const auto seconds = static_cast<unsigned long>(
        esp_timer_get_time() / 1000000LL
    );
    esp_rom_printf("[BoarTag %lu s] %s\r\n", seconds, text);
}

static int64_t currentUtc()
{
    const int64_t utc = utcNow();
    return utc >= cfg::MIN_UTC ? utc : 0;
}

// Jour civil depuis 1970, utile pour appliquer les règles DST de Bruxelles sans dépendre du fuseau système.
static int64_t civilDays(int year, int month, int day)
{
    year -= month <= 2;
    const int era = (year >= 0 ? year : year - 399) / 400;
    const unsigned yoe = static_cast<unsigned>(year - era * 400);
    const unsigned doy = static_cast<unsigned>((153 * (month + (month > 2 ? -3 : 9)) + 2) / 5 + day - 1);
    const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return static_cast<int64_t>(era) * 146097 + static_cast<int64_t>(doe) - 719468;
}

static int sundayIndex(int64_t days)
{
    int weekday = static_cast<int>((days + 4) % 7); // 1970-01-01 était jeudi.
    return weekday < 0 ? weekday + 7 : weekday;
}

static bool brusselsSummerTime(int64_t utc)
{
    const time_t raw = static_cast<time_t>(utc);
    struct tm date{};
    if (gmtime_r(&raw, &date) == nullptr) return false;
    const int year = date.tm_year + 1900;
    const int marchLastSunday = 31 - sundayIndex(civilDays(year, 3, 31));
    const int octoberLastSunday = 31 - sundayIndex(civilDays(year, 10, 31));
    const int64_t dstStart = civilDays(year, 3, marchLastSunday) * 86400LL + 3600LL;
    const int64_t dstEnd = civilDays(year, 10, octoberLastSunday) * 86400LL + 3600LL;
    return utc >= dstStart && utc < dstEnd;
}

static bool brusselsHourReached(int64_t utc, int targetHour)
{
    const int offset = brusselsSummerTime(utc) ? 7200 : 3600;
    const int localHour = static_cast<int>(((utc + offset) % 86400LL) / 3600LL);
    return localHour >= targetHour;
}

static bool checkpoint()
{
    app.version = 1;
    app.health = health.s;
    const bool ok = stateSave(app);
    if (!ok) {
        trace("ERREUR : sauvegarde de l'etat impossible");
    }
    return ok;
}

static void number(cJSON *object, const char *key, double value)
{
    if (std::isfinite(value)) {
        cJSON_AddNumberToObject(object, key, value);
    } else {
        cJSON_AddNullToObject(object, key);
    }
}

static bool postAlert()
{
    const Alert &alert = health.s.alert;
    char eventId[64];
    snprintf(eventId, sizeof(eventId), "%s-%llu", tagId,
             static_cast<unsigned long long>(alert.id));

    cJSON *object = cJSON_CreateObject();
    if (object == nullptr) {
        trace("ERREUR : allocation JSON alerte");
        return false;
    }

    cJSON_AddStringToObject(object, "tagId", tagId);
    cJSON_AddStringToObject(object, "eventId", eventId);
    cJSON_AddStringToObject(object, "alertType", "LOW_ACTIVITY");
    number(object, "timestamp", alert.id);
    number(object, "vedba24h", alert.observed);
    number(object, "baselineVedba", alert.baseline);
    number(object, "thresholdRatio", 0.8);
    number(object, "coverage", alert.coverage);
    number(object, "windowHours", 24);

    char *json = cJSON_PrintUnformatted(object);
    bool ok = false;
    if (json != nullptr) {
        trace("AVANT POST /alert");
        ok = networkPost("/alert", json);
        trace("APRES POST /alert : %s", ok ? "OK" : "ECHEC");
        cJSON_free(json);
    }
    cJSON_Delete(object);
    return ok;
}

static bool postDaily(const DailyReport &report,uint32_t originId)
{
    cJSON *object = cJSON_CreateObject();
    if (object == nullptr) {
        trace("ERREUR : allocation JSON rapport");
        return false;
    }

    char originTag[24];
    snprintf(originTag,sizeof(originTag),"BT_%06lX",static_cast<unsigned long>(originId&0xFFFFFFU));
    char eventId[64];
    snprintf(eventId, sizeof(eventId), "%s-day-%llu", originTag,
             static_cast<unsigned long long>(report.id));

    cJSON_AddStringToObject(object, "tagId", originTag);
    cJSON_AddStringToObject(object, "eventId", eventId);
    cJSON_AddStringToObject(object, "recordType", "DAILY");
    number(object, "timestamp", report.utc);
    number(object, "utcDay", report.id);
    number(object, "vedba", report.vedba);
    number(object, "baselineVedba",
           report.baselineReady ? report.baseline : NAN);
    number(object, "validBursts", report.validBursts);
    number(object, "batteryVoltage", report.volts);
    cJSON_AddBoolToObject(object, "batteryCalibrated", report.batteryCalibrated);
    cJSON_AddBoolToObject(object, "gpsValid", report.fix.valid);
    number(object, "latitude", report.fix.valid ? report.fix.lat : NAN);
    number(object, "longitude", report.fix.valid ? report.fix.lon : NAN);
    number(object, "positionTimestamp", report.positionUtc);

    cJSON *contacts = cJSON_AddArrayToObject(object, "contacts");
    if (contacts == nullptr) {
        cJSON_Delete(object);
        return false;
    }

    for (unsigned i = 0; i < report.contacts.count; ++i) {
        cJSON *contact = cJSON_CreateObject();
        if (contact == nullptr) {
            cJSON_Delete(object);
            return false;
        }
        number(contact, "id", report.contacts.items[i].id);
        number(contact, "rssi", report.contacts.items[i].rssi);
        number(contact, "advertisements", report.contacts.items[i].hits);
        if (!cJSON_AddItemToArray(contacts, contact)) {
            cJSON_Delete(contact);
            cJSON_Delete(object);
            return false;
        }
    }

    char *json = cJSON_PrintUnformatted(object);
    bool ok = false;
    if (json != nullptr) {
        trace("AVANT POST /batch");
        ok = networkPost("/batch", json);
        trace("APRES POST /batch : %s", ok ? "OK" : "ECHEC");
        cJSON_free(json);
    }
    cJSON_Delete(object);
    return ok;
}

// Une session reseau : alerte prioritaire, puis rapports en attente.
// Le budget est controle ENTRE requetes ; leurs delais doivent aussi
// etre limites dans l'implementation reseau de platform.
static void transmit()
{
    if (health.s.pending && !checkpoint()) {
        return;
    }

    const int64_t start = esp_timer_get_time();
    trace("AVANT networkConnect");
    const bool connected = networkConnect();
    trace("APRES networkConnect : %s", connected ? "OK" : "ECHEC");
    if (!connected) {
        return;
    }

    if (health.s.pending) {
        if (!postAlert()) {
            networkDisconnect();
            return;
        }
        health.s.pending = false;
        if (!checkpoint()) {
            // Conserver le meme identifiant pour une reprise idempotente.
            health.s.pending = true;
            networkDisconnect();
            return;
        }
    }

    if (!currentUtc()) {
        trace("AVANT networkSyncTime");
        networkSyncTime();
        trace("APRES networkSyncTime : UTC=%lld",
              static_cast<long long>(currentUtc()));
    }

    for (unsigned slot = 0; slot < cfg::DAILY_QUEUE; ++slot) {
        if (esp_timer_get_time() - start
            > static_cast<int64_t>(cfg::NETWORK_BUDGET_MS) * 1000LL) {
            trace("Budget reseau atteint entre requetes");
            break;
        }
        DailyReport report{};
        if (!dailyGet(slot, report)) {
            continue;
        }
        if (!postDaily(report,tagIdNumeric) || !dailyRemove(slot)) {
            break;
        }
    }

    for (unsigned slot = 0; slot < cfg::RELAY_QUEUE; ++slot) {
        if (esp_timer_get_time() - start
            > static_cast<int64_t>(cfg::NETWORK_BUDGET_MS) * 1000LL) {
            trace("Budget reseau atteint avant la fin des rapports relais");
            break;
        }
        RelayedReport report{};
        if (!relayGet(slot,report)) {
            continue;
        }
        if (!postDaily(report.report,report.originId) || !relayRemove(slot)) {
            break;
        }
    }

    trace("AVANT networkDisconnect");
    networkDisconnect();
    trace("APRES networkDisconnect");
}

static bool makeDaily(int64_t utc, const BatteryReading &battery)
{
    // Ne pas indexer le tampon horaire avec une date inconnue.
    if (utc < cfg::MIN_UTC) {
        return false;
    }

    const int64_t day = utc / 86400LL;
    if (utc % 86400LL < 1800 || app.lastReportDay >= day - 1) {
        return false;
    }

    DailyReport report{};
    report.version = 1;
    report.id = day - 1;
    report.utc = utc;
    report.fix = app.lastFix;
    report.positionUtc = app.lastFix.valid ? app.lastFix.utc : 0;
    report.volts = battery.valid ? battery.volts : NAN;
    report.batteryCalibrated = battery.calibrated;
    report.baselineReady = health.ready();
    report.baseline = health.s.baseline;
    report.vedba = NAN;

    float coverage = 0.0f;
    health.window(day * 24 - 1, report.vedba, coverage);

    for (int j = 0; j < 24; ++j) {
        const int64_t key = day * 24 - 1 - j;
        const auto &hour = health.s.hours[key % 25];
        if (hour.key == key) {
            report.validBursts += hour.count;
        }
    }

    contactsSnapshot(static_cast<uint32_t>(day - 1), report.contacts);
    if (!dailySave(report)) {
        trace("ERREUR : rapport quotidien non sauvegarde");
        return false;
    }

    const int64_t previousDay = app.lastReportDay;
    app.lastReportDay = day - 1;
    if (!checkpoint()) {
        app.lastReportDay = previousDay;
        // Ne pas purger les contacts si le marqueur n'est pas persiste.
        return false;
    }

    contactsPurge(day - 1);
    trace("Rapport quotidien sauvegarde : jour=%lld, rafales=%u",
          static_cast<long long>(day - 1),
          static_cast<unsigned>(report.validBursts));
    return true;
}

extern "C" void app_main()
{
    trace("Entree dans app_main");

    trace("AVANT configuration fuseau UTC");
    if (setenv("TZ", "UTC0", 1) != 0) {
        trace("ATTENTION : setenv TZ a echoue");
    }
    tzset();
    trace("APRES configuration fuseau UTC");

    trace("AVANT storeInit");
    storeInit();
    trace("APRES storeInit");

    trace("AVANT hardwareInit");
    hardwareInit();
    trace("APRES hardwareInit");

    const bool timerWake = esp_sleep_get_wakeup_cause()==ESP_SLEEP_WAKEUP_TIMER;
    leds::init();
    // Signal LED au demarrage uniquement. Le clignotement de 300 ms a chaque
    // reveil (~2 300 fois/jour auparavant) gardait le CPU eveille pour rien.
    if(!timerWake){
        leds::startup();
    }

    trace("LED initialisees et eteintes");

    trace("AVANT stateLoad");
    bool stateLoaded = timerWake && app.version==1;
    if (stateLoaded) {
        health.s = app.health;
    } else {
        app = AppState{};
        app.version = 1;
        app.lastGpsDay = -1;
        app.lastReportDay = -1;
        app.lastWifiDay = -1;
        stateLoaded = stateLoad(app);
        if (stateLoaded) health.s = app.health;
        lastSavedHour=-1;
        lastEvent=0;
        alertRetryCycles=0;
        bootstrapWakeCount=0;
        rfAllowedState=false;
        batteryStateInitialized=false;
    }
    trace("APRES stateLoad : %s",
          stateLoaded ? "etat charge" : "aucun etat valide charge");

    // Un chargement echoue ne doit pas laisser un etat partiellement lu.
    if (!stateLoaded) {
        app = AppState{};
        app.version = 1;
        app.lastGpsDay = -1;
        app.lastReportDay = -1;
        app.lastWifiDay = -1;
    }

    uint8_t mac[6]{};
    trace("AVANT lecture MAC");
    ESP_ERROR_CHECK(esp_efuse_mac_get_default(mac));
    const uint32_t id = (static_cast<uint32_t>(mac[3]) << 16)
                      | (static_cast<uint32_t>(mac[4]) << 8)
                      | mac[5];
    tagIdNumeric=id;
    snprintf(tagId, sizeof(tagId), "BT_%06lX", static_cast<unsigned long>(id));
    trace("APRES lecture MAC : %s", tagId);

    trace("AVANT rtcLoad");
    rtcLoad();
    trace("APRES rtcLoad : UTC=%lld", static_cast<long long>(currentUtc()));

    // Chaque reveil fait une rafale. Avec l'heure UTC, les reveils sont alignes
    // sur les multiples de BURST_PERIOD_S ; un sur BLE_SLOT_PERIOD_S/BURST_PERIOD_S
    // ouvre aussi le creneau BLE commun a tous les tags.
    const bool sampleDue=true;
    bool bleDue=!timerWake;
    int64_t slotStartMs=0;
    {
        const int64_t nowMs=utcNowMs();
        if(nowMs!=0){
            const int64_t periodMs=int64_t(cfg::BURST_PERIOD_S)*1000LL;
            const int64_t boundaryMs=((nowMs+periodMs/2)/periodMs)*periodMs;
            if((boundaryMs/1000LL)%cfg::BLE_SLOT_PERIOD_S==0){
                bleDue=true;
                slotStartMs=boundaryMs+int64_t(cfg::WAKE_OFFSET_S)*1000LL;
            }
            unsyncedWakes=0;
        }else{
            constexpr uint32_t wakesPerSlot=cfg::BLE_SLOT_PERIOD_S/cfg::BURST_PERIOD_S;
            if(unsyncedWakes++%wakesPerSlot==0)bleDue=true;
        }
    }

    BatteryReading battery{NAN, false, false, false};
    bool rfAllowed = false;
    bool bleReady = false;
    bool stationSeenThisCycle = false;

    int64_t nextBattery = 0;
    int64_t nextStatus = 0;

    trace("Entree dans la boucle principale");

    while (true) {
        int64_t mono = esp_timer_get_time();
        stationSeenThisCycle=false;
        if(alertRetryCycles) --alertRetryCycles;

        if (mono >= nextBattery) {
            trace("AVANT readBattery");
            battery = readBattery();
            trace("APRES readBattery : valide=%d, tension=%.3f V",
                  static_cast<int>(battery.valid),
                  static_cast<double>(battery.volts));
            nextBattery = esp_timer_get_time() + 900000000LL;

            if (battery.valid && std::isfinite(battery.volts)) {
                if (battery.volts <= cfg::BATTERY_STOP_V) {
                    trace("Batterie critique : sauvegarde puis emergencySleep");
                    checkpoint();
                    emergencySleep();
                    // Si cette fonction revient, ne pas poursuivre avec les radios.
                    trace("ERREUR : emergencySleep est revenu");
                    while (true) {
                        vTaskDelay(pdMS_TO_TICKS(1000));
                    }
                }

                if (!batteryStateInitialized) {
                    rfAllowedState = battery.volts >= cfg::BATTERY_RF_OFF_V;
                    batteryStateInitialized = true;
                } else if (battery.volts < cfg::BATTERY_RF_OFF_V) {
                    rfAllowedState = false;
                } else if (battery.volts >= cfg::BATTERY_RF_ON_V) {
                    rfAllowedState = true;
                }
                rfAllowed=rfAllowedState;
            } else {
                rfAllowedState = false;
                rfAllowed = false;
                trace("Batterie non mesurable : GPS/Wi-Fi inhibes");
            }
            trace("Autorisation GPS/Wi-Fi : %s", rfAllowed ? "OUI" : "NON");
        }

        // Creneau BLE en PREMIER, avant la rafale, le GPS et le Wi-Fi, pour
        // que tous les tags l'ouvrent au meme instant.
        const bool bleAllowed=!battery.valid||battery.volts>cfg::BATTERY_STOP_V;
        if (bleAllowed && bleDue) {
            if (slotStartMs != 0) {
                // Reveil volontairement avance : attendre le debut exact en light sleep.
                const int64_t waitMs = slotStartMs - utcNowMs();
                if (waitMs > 0 && waitMs < 120000) {
                    lightSleepMs(static_cast<uint32_t>(waitMs));
                }
            }
            trace("Creneau BLE : annonce + scan simultanes %u ms",
                  static_cast<unsigned>(cfg::BLE_WINDOW_MS));
            bleReady=bleRunCycle(id);
            if (!bleReady) trace("Cycle BLE indisponible");
            stationSeenThisCycle=stationRecentlySeen();
        }

        int64_t utc = currentUtc();
        if (utc != 0) {
            health.advance(utc);
        }

        if (sampleDue) {
            float vedba = NAN;
            trace("AVANT readBurst : acquisition d'environ 10 s");
            const bool burstOk = readBurst(vedba);
            trace("APRES readBurst : resultat=%d, VeDBA=%.6f",
                  static_cast<int>(burstOk), static_cast<double>(vedba));

            if (burstOk && std::isfinite(vedba) && vedba >= 0.0f) {
                const int64_t stamp = currentUtc();
                if (stamp != 0) {
                    const bool accepted = health.add(stamp, vedba);
                    trace("Ajout au detecteur : %s", accepted ? "OK" : "REFUSE");
                } else {
                    trace("VeDBA mesuree, mais non ajoutee : heure UTC inconnue");
                }
            } else {
                trace("Rafale invalide : trou de mesure, pas une valeur nulle");
            }
        }

        utc = currentUtc();
        if (utc != 0) {
            health.advance(utc);
            if (health.s.currentHour != lastSavedHour
                || (health.s.pending && health.s.alert.id != lastEvent)) {
                trace("AVANT sauvegarde horaire/alerte");
                if (checkpoint()) {
                    lastSavedHour = health.s.currentHour;
                    lastEvent = health.s.alert.id;
                }
                trace("APRES sauvegarde horaire/alerte");
            }
        }

        utc = currentUtc();
        if (utc == 0 && rfAllowed
            && (bootstrapWakeCount==0 || bootstrapWakeCount>=cfg::BURSTS_PER_HOUR)) {
            bootstrapWakeCount=1;
            trace("AVANT acquireGps : acquisition initiale UTC/position");
            const Fix fix = acquireGps();
            trace("APRES acquireGps : valide=%d", static_cast<int>(fix.valid));
            if (fix.valid) {
                trace("Position GPS : latitude=%.6f, longitude=%.6f, UTC=%lld",
                      fix.lat, fix.lon, static_cast<long long>(fix.utc));
            } else {
                trace("Position GPS indisponible : aucun fix valide");
            }

            if (fix.valid && fix.utc >= cfg::MIN_UTC) {
                app.lastFix = fix;
                setUtc(fix.utc);
                app.lastGpsDay = fix.utc / 86400LL;
                checkpoint();
            } else {
                trace("AVANT networkConnect : secours pour synchroniser UTC");
                const bool connected = networkConnect();
                trace("APRES networkConnect : %s", connected ? "OK" : "ECHEC");
                if (connected) {
                    trace("AVANT networkSyncTime");
                    networkSyncTime();
                    trace("APRES networkSyncTime");
                    networkDisconnect();
                }
            }
        } else if (utc == 0 && bootstrapWakeCount<cfg::BURSTS_PER_HOUR) {
            ++bootstrapWakeCount;
        } else if (utc != 0) {
            bootstrapWakeCount=0;
        }

        utc = currentUtc();
        if (utc != 0) {
            int64_t day = utc / 86400LL;
            if (rfAllowed && utc % 86400LL >= 1800 && app.lastGpsDay < day) {
                // Persister la tentative avant le GPS pour eviter les boucles apres reset.
                const int64_t previousDay = app.lastGpsDay;
                app.lastGpsDay = day;
                if (checkpoint()) {
                    trace("AVANT acquireGps : tentative quotidienne");
                    const Fix fix = acquireGps();
                    trace("APRES acquireGps : valide=%d", static_cast<int>(fix.valid));
            if (fix.valid) {
                trace("Position GPS : latitude=%.6f, longitude=%.6f, UTC=%lld",
                      fix.lat, fix.lon, static_cast<long long>(fix.utc));
            } else {
                trace("Position GPS indisponible : aucun fix valide");
            }
                    if (fix.valid && fix.utc >= cfg::MIN_UTC) {
                        app.lastFix = fix;
                        setUtc(fix.utc);
                        checkpoint();
                    }
                } else {
                    app.lastGpsDay = previousDay;
                }
            }

            // Le GPS peut avoir recale l'horloge : relire UTC avant tout rapport.
            utc = currentUtc();
            if (utc != 0) {
                health.advance(utc);
                makeDaily(utc, battery);
                day = utc / 86400LL;

                // Wi-Fi seulement si la balise de la borne vient d'etre entendue :
                // inutile d'allumer le Wi-Fi (~8 s) en foret, loin de la borne.
                if (rfAllowed && stationSeenThisCycle
                    && brusselsHourReached(utc, cfg::WIFI_SEND_LOCAL_HOUR)
                    && app.lastWifiDay < day) {
                    const int64_t previousDay = app.lastWifiDay;
                    app.lastWifiDay = day;
                    if (checkpoint()) {
                        transmit();
                    } else {
                        app.lastWifiDay = previousDay;
                    }
                }
            }
        }

        if (rfAllowed && health.s.pending && stationSeenThisCycle
            && alertRetryCycles==0) {
            transmit();
            alertRetryCycles=1; // Nouvelle tentative au prochain creneau BLE ou la borne est vue.
        }

        mono = esp_timer_get_time();
        if (mono >= nextStatus) {
            trace("Cycle termine : UTC=%lld, BLE=%d, GPS/WiFi=%d, reference=%u/7, alerte=%d",
                  static_cast<long long>(currentUtc()),
                  static_cast<int>(bleReady), static_cast<int>(rfAllowed),
                  static_cast<unsigned>(health.s.referenceDays),
                  static_cast<int>(health.s.pending));
            nextStatus = mono + 30000000LL;
        }

        // Un seul reveil par periode de rafale. Avec UTC : viser la prochaine
        // frontiere + WAKE_OFFSET_S (avance de BLE_EARLY_S si c'est un creneau BLE).
        // Sans UTC : periode relative, sans synchronisation entre tags.
        app.health=health.s;
        uint64_t sleepMs=0;
        const int64_t endMs=utcNowMs();
        const int64_t periodMs=int64_t(cfg::BURST_PERIOD_S)*1000LL;
        if (endMs != 0) {
            int64_t boundaryMs=(endMs/periodMs+1)*periodMs;
            int64_t targetMs=0;
            for (;;) {
                targetMs=boundaryMs+int64_t(cfg::WAKE_OFFSET_S)*1000LL;
                if ((boundaryMs/1000LL)%cfg::BLE_SLOT_PERIOD_S==0) {
                    targetMs-=int64_t(cfg::BLE_EARLY_S)*1000LL;
                }
                if (targetMs-endMs >= 1000) break;
                boundaryMs+=periodMs;
            }
            sleepMs=static_cast<uint64_t>(targetMs-endMs);
        } else {
            const int64_t awakeMs=esp_timer_get_time()/1000LL;
            sleepMs=static_cast<uint64_t>(awakeMs+1000<periodMs?periodMs-awakeMs:1000);
        }
        trace("Deep sleep pendant %llu ms",static_cast<unsigned long long>(sleepMs));
        deepSleepFor(sleepMs*1000ULL);
    }
}
