// Tests sur PC du code sans dependance ESP-IDF du firmware de test "marche" :
// parseur NMEA, filtre VeDBA, format et CRC des enregistrements, export CSV.
//
//   g++ -std=c++17 -Wall -Wextra -I../../main test_pc.cpp ../../main/nmea.cpp ../../main/record.cpp -o test_pc
//   ./test_pc                 -> tests unitaires
//   ./test_pc dump > d.txt    -> faux export serie (DONNEES DE TEST, pas une vraie marche)
#include "nmea.h"
#include "record.h"
#include "vedba.h"
#include <cassert>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <random>
#include <string>
#include <vector>

static int failures = 0;
#define CHECK(c) do { if (!(c)) { printf("ECHEC ligne %d : %s\n", __LINE__, #c); ++failures; } } while (0)

static std::string withChecksum(const std::string &body)   // body sans '$' ni '*'
{
    uint8_t s = 0;
    for (char c : body) s ^= uint8_t(c);
    char tail[8];
    snprintf(tail, sizeof(tail), "*%02X", s);
    return "$" + body + tail;
}

static void testNmea()
{
    // Trames d'exemple classiques de la documentation NMEA (checksums publies).
    char rmc[] = "$GPRMC,123519,A,4807.038,N,01131.000,E,022.4,084.4,230394,003.1,W*6A";
    char gga[] = "$GPGGA,123519,4807.038,N,01131.000,E,1,08,0.9,545.4,M,46.9,M,,*47";
    CHECK(nmeaChecksumOk(rmc));
    CHECK(nmeaChecksumOk(gga));
    Rmc r;
    CHECK(parseRmc(rmc, r));
    CHECK(r.fix && r.timeOk);
    CHECK(std::fabs(r.lat - (48 + 7.038 / 60)) < 1e-9);
    CHECK(std::fabs(r.lon - (11 + 31.0 / 60)) < 1e-9);
    CHECK(std::fabs(r.speedMs - 22.4f * 0.514444f) < 1e-4);
    CHECK(std::fabs(r.courseDeg - 84.4f) < 1e-4);
    CHECK(r.msOfDay == (12 * 3600 + 35 * 60 + 19) * 1000);
    // Annee sur 2 chiffres interpretee 2000-2099 : "94" -> 2094.
    CHECK(r.utcMs == daysFromCivil(2094, 3, 23) * 86400000LL + r.msOfDay);
    Gga g;
    CHECK(parseGga(gga, g));
    CHECK(g.quality == 1 && g.sats == 8);
    CHECK(std::fabs(g.hdop - 0.9f) < 1e-6 && std::fabs(g.altM - 545.4f) < 1e-4);

    // Repere connu : 2026-12-15 00:00:00 UTC = 1797292800 s.
    CHECK(daysFromCivil(2026, 12, 15) * 86400LL == 1797292800LL);
    CHECK(daysFromCivil(1970, 1, 1) == 0);

    // Trame de type L70 (talker GN, heure en .000), hemisphere Sud/Ouest.
    std::string s = withChecksum("GNRMC,143015.000,A,5033.7800,N,00441.7000,E,0.85,123.40,151226,,,A");
    std::string w = withChecksum("GPRMC,143015.000,A,3330.0000,S,07030.0000,W,0.00,,151226,,,A");
    std::vector<char> a(s.begin(), s.end()); a.push_back(0);
    std::vector<char> b(w.begin(), w.end()); b.push_back(0);
    CHECK(parseRmc(a.data(), r));
    CHECK(r.fix && std::fabs(r.lat - 50.563) < 1e-6 && std::fabs(r.lon - 4.695) < 1e-6);
    CHECK(r.utcMs == 1797292800000LL + (14 * 3600 + 30 * 60 + 15) * 1000LL);
    CHECK(parseRmc(b.data(), r));
    CHECK(r.lat < 0 && r.lon < 0 && std::isnan(r.courseDeg));

    // Pas de fix : statut V, position vide, heure presente.
    std::string v = withChecksum("GPRMC,143016.000,V,,,,,,,151226,,,N");
    std::vector<char> c(v.begin(), v.end()); c.push_back(0);
    CHECK(parseRmc(c.data(), r));
    CHECK(!r.fix && r.timeOk);

    // Checksum faux, trame tronquee, mauvais type.
    char bad[] = "$GPRMC,123519,A,4807.038,N,01131.000,E,022.4,084.4,230394,003.1,W*6B";
    CHECK(!parseRmc(bad, r));
    char cut[] = "$GPRMC,123519,A,4807.0";
    CHECK(!parseRmc(cut, r));
    char gga2[] = "$GPGGA,123519,4807.038,N,01131.000,E,1,08,0.9,545.4,M,46.9,M,,*47";
    CHECK(!parseRmc(gga2, r));
    // GGA sans fix (champs vides).
    std::string e = withChecksum("GPGGA,143016.000,,,,,0,00,,,M,,M,,");
    std::vector<char> d(e.begin(), e.end()); d.push_back(0);
    CHECK(parseGga(d.data(), g));
    CHECK(g.quality == 0 && g.sats == 0 && std::isnan(g.hdop) && std::isnan(g.altM));
}

// Copie de la boucle VeDBA de readBurst() (firmware/main/hardware.cpp, terrain).
static double terrainVedba(const float (*s)[3], int count, int window)
{
    double sx = 0, sy = 0, sz = 0, total = 0;
    int n = 0;
    for (int i = 0; i < count; i++) {
        sx += s[i][0]; sy += s[i][1]; sz += s[i][2];
        if (i >= window) { sx -= s[i - window][0]; sy -= s[i - window][1]; sz -= s[i - window][2]; }
        if (i < window - 1) continue;
        const double dx = s[i][0] - sx / window, dy = s[i][1] - sy / window, dz = s[i][2] - sz / window;
        total += sqrt(dx * dx + dy * dy + dz * dz);
        ++n;
    }
    return total / n;
}

static void testVedba()
{
    std::mt19937 rng(1);
    std::normal_distribution<float> noise(0.0f, 0.15f);
    static float s[125][3];
    for (int i = 0; i < 125; ++i) {
        const float t = i / 12.5f;
        s[i][0] = 0.05f + 0.3f * std::sin(2 * float(M_PI) * 1.8f * t) + noise(rng);
        s[i][1] = -0.02f + noise(rng);
        s[i][2] = 1.0f + 0.2f * std::cos(2 * float(M_PI) * 1.8f * t) + noise(rng);
    }
    VedbaFilter<25> f;
    double sum = 0;
    int n = 0;
    for (int i = 0; i < 125; ++i) {
        float v;
        if (f.push(s[i][0], s[i][1], s[i][2], v)) { sum += v; ++n; }
        CHECK(n == (i >= 24 ? i - 23 : 0));
    }
    CHECK(n == 101);
    const double ref = terrainVedba(s, 125, 25);
    printf("VeDBA moyen : filtre continu %.6f g, algorithme terrain %.6f g\n", sum / n, ref);
    CHECK(std::fabs(sum / n - ref) < 1e-5);
    // Immobile, gravite seule : VeDBA nul.
    f.reset();
    float v = -1;
    for (int i = 0; i < 30; ++i) f.push(0, 0, 1, v);
    CHECK(std::fabs(v) < 1e-6);
}

static LogRecord makeRecord(uint32_t seq, bool fix)
{
    LogRecord r;
    memset(&r, 0, sizeof(r));
    r.session = 3;
    r.seq = seq;
    r.uptimeMs = 10000 + seq * 1000;
    r.utcMs = 1797348600000LL + seq * 1000LL;
    r.gpsUtcMs = fix ? r.utcMs - 400 : 0;
    r.latE7 = fix ? 505630000 + int32_t(seq) * 80 : 0;
    r.lonE7 = fix ? 46950000 + int32_t(seq) * 50 : 0;
    r.speedCms = fix ? 135 : rec::NONE_U16;
    r.courseCdeg = fix ? 4500 : rec::NONE_U16;
    r.hdopX100 = fix ? 95 : rec::NONE_U16;
    r.sats = fix ? 9 : 2;
    r.altDm = fix ? 1612 : rec::NONE_I16;
    r.flags = rec::F_UTC | (fix ? rec::F_FIX | rec::F_GGA : 0);
    r.battMv = 4012;
    r.nAcc = 13;
    r.nVedba = seq < 2 ? 0 : 13;
    r.nRaw = 13;
    r.accMean[0] = 0.01f; r.accMean[1] = -0.02f; r.accMean[2] = 0.99f;
    r.vedbaMean = seq < 2 ? NAN : 0.12f + 0.01f * float(seq % 5);
    for (int i = 0; i < 13; ++i) { r.raw[i][0] = int16_t(100 + i); r.raw[i][1] = -200; r.raw[i][2] = 8192; }
    recordSeal(r);
    return r;
}

static void testRecord()
{
    CHECK(sizeof(LogRecord) == 176);
    LogRecord r = makeRecord(5, true);
    CHECK(recordValid(r));
    r.latE7 += 1;
    CHECK(!recordValid(r));          // CRC detecte la modification
    LogRecord blank;
    memset(&blank, 0xFF, sizeof(blank));
    CHECK(recordBlank(blank) && !recordValid(blank));
    // CRC-32 IEEE : valeur de reference de "123456789".
    CHECK(crc32("123456789", 9) == 0xCBF43926U);

    // Pire cas de longueur d'une ligne d'export : tout au maximum.
    LogRecord w;
    memset(&w, 0, sizeof(w));
    w.session = 65535; w.seq = 4294967295U; w.uptimeMs = 4294967295U;
    w.utcMs = -9000000000000000000LL; w.gpsUtcMs = -9000000000000000000LL;
    w.latE7 = INT32_MIN; w.lonE7 = INT32_MIN;
    w.speedCms = w.courseCdeg = w.hdopX100 = 65535; w.sats = 255; w.altDm = INT16_MIN;
    w.flags = 255; w.battMv = 65535; w.nAcc = 255; w.nVedba = 255; w.nRaw = rec::MAX_RAW;
    w.accMean[0] = w.accMean[1] = w.accMean[2] = -3.99999f; w.vedbaMean = 6.99999f;
    for (auto &x : w.raw) x[0] = x[1] = x[2] = INT16_MIN;
    char line[768];
    const int n = recordCsvLine(w, line, sizeof(line));
    printf("Ligne d'export la plus longue : %d caracteres (tampon du firmware : 768)\n", n);
    CHECK(n > 0 && n < 767);

    char header[256];
    recordCsvHeader(header, sizeof(header));
    int commas = 0;
    for (const char *p = header; *p; ++p) commas += *p == ',';
    r = makeRecord(1, false);
    recordCsvLine(r, line, sizeof(line));
    int commasLine = 0;
    for (const char *p = line; *p; ++p) commasLine += *p == ',';
    CHECK(commas == commasLine);     // meme nombre de colonnes, champs vides compris
}

// Faux export serie, au format exact du firmware, pour tester tools/marche.py.
// DONNEES DE TEST : position synthetique en ligne droite, pas une vraie marche.
static void fakeDump()
{
    char line[768];
    printf("ets Jun  8 2016 00:22:57\n(bruit de demarrage)\n");
    printf("#DEBUT_EXPORT,14521,32,31\n");
    recordCsvHeader(line, sizeof(line));
    printf("#COLONNES,%s\n", line);
    for (uint32_t i = 0; i < 30; ++i) {
        const LogRecord r = makeRecord(i, i >= 3);
        recordCsvLine(r, line, sizeof(line));
        printf("R,%s\n", line);
        if (i == 10) printf("R,%s\n", line);   // doublon d'heure GPS : doit etre retire
    }
    printf("#ILLISIBLE,31\n#FIN,31\nMENU> \n");
}

int main(int argc, char **argv)
{
    if (argc > 1 && !strcmp(argv[1], "dump")) { fakeDump(); return 0; }
    testNmea();
    testVedba();
    testRecord();
    printf(failures ? "%d ECHEC(S)\n" : "Tous les tests passent.\n", failures);
    return failures ? 1 : 0;
}
