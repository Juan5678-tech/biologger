// Firmware de TEST "marche" pour le WildFi REV7 (BoarTag).
//
// But : enregistrer une vraie marche (GPS + accelerometre + heure) pour produire
// un CSV de type Movebank et une carte a partir de donnees REELLES.
// Ce n'est pas le firmware terrain : GPS et BMI270 tournent en continu, sans
// BLE ni Wi-Fi. Autonomie bien plus courte que le profil 6 mois.
//
// Deroulement :
//   1. Au demarrage, 5 s pour taper "menu" + Entree sur le port serie (115200 bauds).
//   2. Sans commande : nouvelle session d'enregistrement, ajoutee au journal flash.
//      Un enregistrement par trame RMC du GPS (1 Hz), ou par seconde sans GPS.
//   3. Pour recuperer les donnees : brancher l'adaptateur serie, lancer
//      tools/marche.py recuperer (il tape "menu" puis "d" tout seul).
#include "config.h"
#include "hardware.h"
#include "leds.h"
#include "nmea.h"
#include "record.h"
#include "storage.h"
#include "vedba.h"

#include "driver/uart.h"
#include "driver/uart_vfs.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>

static uint32_t nowMs() { return uint32_t(esp_timer_get_time() / 1000); }

// ---------------------------------------------------------------- console
static void consoleInit()
{
    // RX de l'UART0 (GPIO3) en pull-up : sans adaptateur branche, la broche
    // flottante ne doit pas produire de faux caracteres.
    gpio_pullup_en(GPIO_NUM_3);
    uart_driver_install(UART_NUM_0, 1024, 0, 0, nullptr, 0);
    uart_vfs_dev_use_driver(UART_NUM_0);
    setvbuf(stdout, nullptr, _IOLBF, 0);
}

// Lit une ligne (sans echo excessif). Renvoie la longueur, -1 si delai depasse.
static int readLine(char *buf, size_t size, uint32_t timeoutMs)
{
    size_t n = 0;
    const uint32_t start = nowMs();
    while (timeoutMs == 0 || nowMs() - start < timeoutMs) {
        uint8_t c;
        if (uart_read_bytes(UART_NUM_0, &c, 1, pdMS_TO_TICKS(20)) != 1) continue;
        if (c == '\r' || c == '\n') {
            if (n == 0) continue;
            buf[n] = 0;
            printf("\n");
            return int(n);
        }
        if (c == 8 || c == 127) { if (n) --n; continue; }
        if (c < 32 || c > 126) continue;
        if (n + 1 < size) {
            buf[n++] = char(c);
            putchar(c);
            fflush(stdout);
        }
    }
    return -1;
}

// Detection non bloquante du mot "menu" pendant l'enregistrement.
static bool menuRequested()
{
    static char tail[8];
    static size_t len = 0;
    uint8_t c;
    while (uart_read_bytes(UART_NUM_0, &c, 1, 0) == 1) {
        if (c == '\r' || c == '\n') {
            tail[len] = 0;
            const bool hit = len == 4 && strcmp(tail, "menu") == 0;
            len = 0;
            if (hit) return true;
        } else if (len < sizeof(tail) - 1) {
            tail[len++] = char(c);
        } else {
            len = 0;
        }
    }
    return false;
}

// ---------------------------------------------------------------- menu
static void printStatus()
{
    const StorageInfo &s = storageInfo();
    const unsigned freeRec = s.capacity - s.used;
    printf("Journal : %u enregistrements valides, %u illisibles, %u/%u emplacements utilises\n",
           unsigned(s.valid), unsigned(s.corrupted), unsigned(s.used), unsigned(s.capacity));
    printf("Place restante : %u enregistrements (~%u min a 1 Hz). Derniere session : %u\n",
           freeRec, freeRec / 60, unsigned(s.lastSession));
    const float v = batteryVolts();
    if (std::isfinite(v)) printf("Pile : %.2f V\n", double(v));
    else printf("Pile : lecture indisponible\n");
    const int64_t utc = utcNowMs();
    if (utc) {
        const time_t t = time_t(utc / 1000);
        tm g{};
        gmtime_r(&t, &g);
        printf("Heure systeme (UTC) : %04d-%02d-%02d %02d:%02d:%02d\n", g.tm_year + 1900,
               g.tm_mon + 1, g.tm_mday, g.tm_hour, g.tm_min, g.tm_sec);
    } else {
        printf("Heure systeme : inconnue (sera reglee par le GPS)\n");
    }
}

static void dump()
{
    const StorageInfo &s = storageInfo();
    static char line[768];
    printf("#DEBUT_EXPORT,%u,%u,%u\n", unsigned(s.capacity), unsigned(s.used), unsigned(s.valid));
    recordCsvHeader(line, sizeof(line));
    printf("#COLONNES,%s\n", line);
    unsigned ok = 0;
    LogRecord r;
    for (uint32_t i = 0; i < s.used; ++i) {
        if (storageRead(i, r) && recordValid(r) && recordCsvLine(r, line, sizeof(line)) > 0) {
            printf("R,%s\n", line);
            ++ok;
        } else {
            printf("#ILLISIBLE,%u\n", unsigned(i));
        }
        if ((i & 31) == 31) vTaskDelay(1);
    }
    printf("#FIN,%u\n", ok);
    fflush(stdout);
}

static void eraseProgress(unsigned pct)
{
    if (pct % 10 == 0) { printf("  %u %%\n", pct); fflush(stdout); }
}

// Renvoie quand l'utilisateur demande de (re)lancer l'enregistrement.
static void menu()
{
    leds::off();
    printf("\n=== MENU (firmware test marche) ===\n"
           "  s : etat du journal    d : exporter (CSV)    e : effacer le journal\n"
           "  g : demarrer une session d'enregistrement\n");
    char cmd[32];
    while (true) {
        printf("MENU> ");
        fflush(stdout);
        if (readLine(cmd, sizeof(cmd), 0) < 0) continue;
        if (!strcmp(cmd, "s")) {
            printStatus();
        } else if (!strcmp(cmd, "d")) {
            dump();
        } else if (!strcmp(cmd, "e")) {
            printf("Tout le journal sera perdu. Tapez EFFACER pour confirmer : ");
            fflush(stdout);
            if (readLine(cmd, sizeof(cmd), 30000) > 0 && !strcmp(cmd, "EFFACER")) {
                printf("Effacement (~30 s)...\n");
                printf(storageErase(eraseProgress) ? "Journal efface.\n" : "ERREUR d'effacement.\n");
            } else {
                printf("Annule.\n");
            }
        } else if (!strcmp(cmd, "g")) {
            return;
        } else if (strcmp(cmd, "menu")) {
            printf("Commande inconnue : %s\n", cmd);
        }
    }
}

// ---------------------------------------------------------------- acquisition
struct Pending {
    bool hasRmc = false, hasGga = false, ggaMatched = false;
    Rmc rmc{};
    Gga gga{};
};

struct Accum {
    double sum[3] = {0, 0, 0};
    double vedbaSum = 0;
    unsigned nAcc = 0, nVedba = 0, nRaw = 0;
    int16_t raw[rec::MAX_RAW][3]{};
    uint8_t flags = 0;
};

enum class StopReason { Menu, Full, Battery };

static StopReason logSession()
{
    const uint16_t session = uint16_t(storageInfo().lastSession + 1);
    printf("\n>>> Session %u : enregistrement en cours. Tapez \"menu\" + Entree pour arreter.\n",
           unsigned(session));
    fflush(stdout);

    powerGps(true);
    bool imuOk = imuStart();
    if (!imuOk) printf("ATTENTION : BMI270 absent ou muet, nouvel essai toutes les 5 s.\n");

    static const int bauds[] = {9600, 115200, 4800, 19200, 38400, 57600};
    int baudIndex = 0;
    gpsSetBaud(bauds[0]);

    VedbaFilter<cfg::STATIC_WINDOW> filter;
    Accum acc;
    Pending pend;
    char nmea[128];
    size_t nmeaLen = 0;
    uint32_t seq = 0, fixes = 0;
    uint16_t battMv = 0;
    bool batterySeenHigh = false, rtcWritten = false, lastFix = false;
    int lowCount = 0;
    LogRecord last{};
    const uint32_t t0 = nowMs();
    uint32_t lastClose = t0, lastNmea = t0, lastBaudSwitch = t0, lastRmc = 0;
    uint32_t lastFifo = t0, lastImuRetry = t0, lastBattery = t0 - cfg::BATTERY_PERIOD_MS;
    uint32_t lastLed = t0, lastPrint = t0;
    bool ledOn = false;

    auto closeRecord = [&](uint32_t now) -> bool {
        LogRecord r;
        memset(&r, 0, sizeof(r));
        r.session = session;
        r.seq = seq++;
        r.uptimeMs = now;
        r.utcMs = utcNowMs();
        r.speedCms = rec::NONE_U16;
        r.courseCdeg = rec::NONE_U16;
        r.hdopX100 = rec::NONE_U16;
        r.sats = rec::NONE_U8;
        r.altDm = rec::NONE_I16;
        r.flags = acc.flags;
        if (r.utcMs) r.flags |= rec::F_UTC;
        if (lastRmc == 0 || now - lastRmc > cfg::GPS_SILENT_MS) r.flags |= rec::F_GPS_SILENT;
        if (pend.hasRmc) {
            if (pend.rmc.timeOk) r.gpsUtcMs = pend.rmc.utcMs;
            if (pend.rmc.fix) {
                r.flags |= rec::F_FIX;
                r.latE7 = int32_t(llround(pend.rmc.lat * 1e7));
                r.lonE7 = int32_t(llround(pend.rmc.lon * 1e7));
                if (std::isfinite(pend.rmc.speedMs))
                    r.speedCms = uint16_t(std::fmin(65534.0, std::round(pend.rmc.speedMs * 100.0)));
                if (std::isfinite(pend.rmc.courseDeg) && pend.rmc.courseDeg >= 0 && pend.rmc.courseDeg < 360)
                    r.courseCdeg = uint16_t(std::round(pend.rmc.courseDeg * 100.0)) % 36000;
            }
        }
        if (pend.hasGga) {
            if (pend.ggaMatched) r.flags |= rec::F_GGA;
            if (pend.gga.sats >= 0 && pend.gga.sats < 255) r.sats = uint8_t(pend.gga.sats);
            if (std::isfinite(pend.gga.hdop) && pend.gga.hdop >= 0 && pend.gga.hdop < 655)
                r.hdopX100 = uint16_t(std::round(pend.gga.hdop * 100.0));
            if (std::isfinite(pend.gga.altM) && std::fabs(pend.gga.altM) < 3000)
                r.altDm = int16_t(std::round(pend.gga.altM * 10.0));
        }
        r.battMv = battMv;
        r.nAcc = uint8_t(acc.nAcc > 255 ? 255 : acc.nAcc);
        r.nVedba = uint8_t(acc.nVedba > 255 ? 255 : acc.nVedba);
        r.nRaw = uint8_t(acc.nRaw);
        for (int k = 0; k < 3; ++k) r.accMean[k] = acc.nAcc ? float(acc.sum[k] / acc.nAcc) : 0.0f;
        r.vedbaMean = acc.nVedba ? float(acc.vedbaSum / acc.nVedba) : NAN;
        memcpy(r.raw, acc.raw, sizeof(r.raw));
        recordSeal(r);
        const bool ok = storageAppend(r);
        lastFix = (r.flags & rec::F_FIX) != 0;
        if (lastFix) ++fixes;
        last = r;
        acc = Accum{};
        pend = Pending{};
        lastClose = now;
        return ok || storageInfo().used < storageInfo().capacity;
    };

    auto addSample = [&](const int16_t s[3]) {
        const float x = s[0] / cfg::ACC_LSB_PER_G, y = s[1] / cfg::ACC_LSB_PER_G, z = s[2] / cfg::ACC_LSB_PER_G;
        acc.sum[0] += x; acc.sum[1] += y; acc.sum[2] += z;
        ++acc.nAcc;
        float v;
        if (filter.push(x, y, z, v)) { acc.vedbaSum += v; ++acc.nVedba; }
        if (acc.nRaw < unsigned(rec::MAX_RAW)) {
            memcpy(acc.raw[acc.nRaw], s, 3 * sizeof(int16_t));
            ++acc.nRaw;
        } else {
            acc.flags |= rec::F_RAW_CUT;
        }
    };

    while (true) {
        const uint32_t now = nowMs();

        // --- GPS : assembler les lignes NMEA ---
        uint8_t buf[256];
        const int n = gpsRead(buf, sizeof(buf), 10);
        for (int i = 0; i < n; ++i) {
            const char c = char(buf[i]);
            if (c == '$') nmeaLen = 0;
            if (c == '\r' || c == '\n') {
                if (nmeaLen == 0) continue;
                nmea[nmeaLen] = 0;
                nmeaLen = 0;
                if (!nmeaChecksumOk(nmea)) continue;
                lastNmea = nowMs();
                Rmc rmc;
                Gga gga;
                if (parseRmc(nmea, rmc)) {
                    // Nouvelle seconde GPS : fermer la precedente (RMC + GGA + accelero).
                    if (!closeRecord(lastNmea)) return StopReason::Full;
                    pend.hasRmc = true;
                    pend.rmc = rmc;
                    lastRmc = lastNmea;
                    if (rmc.fix && rmc.timeOk) {
                        const int64_t sys = utcNowMs();
                        if (sys == 0 || llabs(sys - rmc.utcMs) > 2000) setUtcMs(rmc.utcMs);
                        if (!rtcWritten) { rtcStore(rmc.utcMs / 1000); rtcWritten = true; }
                    }
                } else if (parseGga(nmea, gga)) {
                    if (pend.hasRmc && gga.msOfDay == pend.rmc.msOfDay) {
                        pend.gga = gga; pend.hasGga = true; pend.ggaMatched = true;
                    } else if (!pend.hasRmc) {
                        pend.gga = gga; pend.hasGga = true;
                    }
                }
            } else if (nmeaLen < sizeof(nmea) - 1) {
                nmea[nmeaLen++] = c;
            } else {
                nmeaLen = 0;   // ligne trop longue : ignoree
            }
        }
        // Aucune trame valide : essayer un autre debit (le L70 est a 9600 par defaut).
        if (now - lastNmea > cfg::BAUD_PROBE_MS && now - lastBaudSwitch > cfg::BAUD_PROBE_MS) {
            baudIndex = (baudIndex + 1) % int(sizeof(bauds) / sizeof(bauds[0]));
            gpsSetBaud(bauds[baudIndex]);
            lastBaudSwitch = now;
            printf("GPS muet : essai a %d bauds\n", bauds[baudIndex]);
        }

        // --- Accelerometre : vider la FIFO ---
        if (now - lastFifo >= cfg::FIFO_POLL_MS) {
            lastFifo = now;
            if (imuOk) {
                int16_t samples[64][3];
                bool overflow = false;
                const int k = imuReadFifo(samples, 64, overflow);
                if (k < 0) {
                    acc.flags |= rec::F_IMU_ERR;
                    imuOk = false;
                    filter.reset();
                } else {
                    if (overflow) { acc.flags |= rec::F_FIFO_OVF; filter.reset(); }
                    for (int i = 0; i < k; ++i) addSample(samples[i]);
                }
            } else {
                acc.flags |= rec::F_IMU_ERR;
                if (now - lastImuRetry > 5000) {
                    lastImuRetry = now;
                    imuStop();
                    imuOk = imuStart();
                    filter.reset();
                }
            }
        }

        // --- Sans RMC recente : fermer quand meme un enregistrement par seconde ---
        const bool gpsActive = lastRmc != 0 && now - lastRmc < cfg::GPS_SILENT_MS;
        if (now - lastClose >= (gpsActive ? 1500u : 1000u)) {
            if (!closeRecord(now)) return StopReason::Full;
        }

        // --- Pile ---
        if (now - lastBattery >= cfg::BATTERY_PERIOD_MS) {
            lastBattery = now;
            const float v = batteryVolts();
            battMv = std::isfinite(v) ? uint16_t(std::lround(v * 1000)) : 0;
            if (std::isfinite(v) && v > 3.5f) batterySeenHigh = true;
            // Protection uniquement si une vraie pile a ete vue (> 3,5 V) :
            // sur une alimentation de banc a 3,3 V, elle couperait tout de suite.
            lowCount = (batterySeenHigh && std::isfinite(v) && v < cfg::BATTERY_STOP_V) ? lowCount + 1 : 0;
            if (lowCount >= 3) {
                closeRecord(now);
                return StopReason::Battery;
            }
        }

        // --- LED : un flash toutes les 5 s, vert = position GPS, rouge = pas de position ---
        if (!ledOn && now - lastLed >= cfg::LED_PERIOD_MS) {
            lastLed = now;
            ledOn = true;
            if (lastFix) leds::green(true); else leds::red(true);
        } else if (ledOn && now - lastLed >= cfg::LED_ON_MS) {
            ledOn = false;
            leds::off();
        }

        // --- Etat sur le port serie toutes les 10 s (utile au banc) ---
        if (now - lastPrint >= 10000) {
            lastPrint = now;
            printf("[s%u] %u enr., %u avec position | fix=%d sats=%d hdop=%.2f vedba=%.3f g | pile=%u mV | libre=%u\n",
                   unsigned(session), unsigned(seq), unsigned(fixes), lastFix ? 1 : 0,
                   last.sats == rec::NONE_U8 ? -1 : int(last.sats),
                   last.hdopX100 == rec::NONE_U16 ? -1.0 : last.hdopX100 / 100.0,
                   std::isfinite(last.vedbaMean) ? double(last.vedbaMean) : -1.0,
                   unsigned(battMv), unsigned(storageInfo().capacity - storageInfo().used));
            fflush(stdout);
        }

        if (menuRequested()) {
            closeRecord(nowMs());
            return StopReason::Menu;
        }
        vTaskDelay(1);
    }
}

static void stopPeripherals()
{
    imuStop();
    powerGps(false);
    leds::off();
}

extern "C" void app_main()
{
    hardwareInit();
    leds::init();
    consoleInit();
    rtcLoad();   // heure approximative avant le premier fix GPS (si la RTC est reglee)

    printf("\n=== BoarTag WildFi REV7 : firmware de TEST marche (GPS + accelerometre) ===\n");
    StorageInfo info;
    if (!storageInit(info)) {
        printf("ERREUR : partition \"marche\" introuvable. Flasher avec partitions.csv de ce projet.\n");
        leds::red(true);
        while (true) vTaskDelay(pdMS_TO_TICKS(1000));
    }
    if (info.valid == 0 && info.used > 0) {
        // Ancien contenu d'un autre firmware (aucun enregistrement reconnu) : effacer.
        printf("Partition jamais initialisee : effacement (~30 s)...\n");
        storageErase(eraseProgress);
    }
    printStatus();

    printf("Tapez \"menu\" + Entree dans les %u s pour le menu (export / effacement)...\n",
           unsigned(cfg::MENU_WINDOW_MS / 1000));
    fflush(stdout);
    leds::green(true);
    char line[16];
    const bool wantMenu = readLine(line, sizeof(line), cfg::MENU_WINDOW_MS) > 0 && !strcmp(line, "menu");
    leds::off();
    if (wantMenu) menu();

    while (true) {
        const StopReason why = logSession();
        stopPeripherals();
        if (why == StopReason::Battery) {
            printf("Pile sous %.2f V : arret et sommeil profond (reset pour repartir).\n",
                   double(cfg::BATTERY_STOP_V));
            fflush(stdout);
            vTaskDelay(pdMS_TO_TICKS(200));
            deepSleepForever();
        }
        if (why == StopReason::Full) {
            printf("Journal PLEIN : enregistrement arrete. Exporter (d) puis effacer (e).\n");
            leds::red(true);
        }
        menu();
    }
}
