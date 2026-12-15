#include "record.h"
#include <cinttypes>
#include <cmath>
#include <cstdio>
#include <cstring>

uint32_t crc32(const void *data, size_t len)
{
    // CRC-32 IEEE (polynome reflechi 0xEDB88320), meme resultat que zlib.crc32.
    const uint8_t *p = static_cast<const uint8_t *>(data);
    uint32_t c = 0xFFFFFFFFU;
    for (size_t i = 0; i < len; ++i) {
        c ^= p[i];
        for (int k = 0; k < 8; ++k) c = (c >> 1) ^ (0xEDB88320U & (0U - (c & 1U)));
    }
    return ~c;
}

void recordSeal(LogRecord &r)
{
    r.magic = rec::MAGIC;
    r.version = rec::VERSION;
    r.crc = crc32(&r, offsetof(LogRecord, crc));
}

bool recordValid(const LogRecord &r)
{
    return r.magic == rec::MAGIC && r.version == rec::VERSION &&
           r.crc == crc32(&r, offsetof(LogRecord, crc));
}

bool recordBlank(const LogRecord &r)
{
    const uint8_t *p = reinterpret_cast<const uint8_t *>(&r);
    for (size_t i = 0; i < sizeof(r); ++i) if (p[i] != 0xFF) return false;
    return true;
}

int recordCsvHeader(char *buf, size_t size)
{
    return snprintf(buf, size,
        "session,seq,uptime_ms,utc_ms,gps_utc_ms,lat_e7,lon_e7,speed_cms,course_cdeg,"
        "hdop_x100,sats,alt_dm,flags,batt_mv,acc_x_g,acc_y_g,acc_z_g,vedba_g,"
        "n_acc,n_vedba,n_raw,raw_lsb");
}

int recordCsvLine(const LogRecord &r, char *buf, size_t size)
{
    int n = snprintf(buf, size,
        "%u,%" PRIu32 ",%" PRIu32 ",%" PRId64 ",%" PRId64 ",%" PRId32 ",%" PRId32
        ",%u,%u,%u,%u,%d,%u,%u,",
        unsigned(r.session), r.seq, r.uptimeMs, r.utcMs, r.gpsUtcMs, r.latE7, r.lonE7,
        unsigned(r.speedCms), unsigned(r.courseCdeg), unsigned(r.hdopX100), unsigned(r.sats),
        int(r.altDm), unsigned(r.flags), unsigned(r.battMv));
    if (n < 0 || size_t(n) >= size) return -1;
    // Moyennes x, y, z vides si aucun echantillon pendant la seconde.
    int m = r.nAcc ? snprintf(buf + n, size - n, "%.5f,%.5f,%.5f,", double(r.accMean[0]),
                              double(r.accMean[1]), double(r.accMean[2]))
                   : snprintf(buf + n, size - n, ",,,");
    if (m < 0 || size_t(n + m) >= size) return -1;
    n += m;
    // VeDBA vide si aucune valeur (debut de session : 24 premiers points).
    m = std::isfinite(r.vedbaMean) ? snprintf(buf + n, size - n, "%.5f", double(r.vedbaMean)) : 0;
    if (m < 0 || size_t(n + m) >= size) return -1;
    n += m;
    m = snprintf(buf + n, size - n, ",%u,%u,%u,", unsigned(r.nAcc), unsigned(r.nVedba), unsigned(r.nRaw));
    if (m < 0 || size_t(n + m) >= size) return -1;
    n += m;
    // Brut : "x;y;z|x;y;z|..." (pas de virgule, pour rester une seule colonne CSV).
    const int nRaw = r.nRaw <= rec::MAX_RAW ? r.nRaw : rec::MAX_RAW;
    for (int i = 0; i < nRaw; ++i) {
        m = snprintf(buf + n, size - n, "%s%d;%d;%d", i ? "|" : "",
                     int(r.raw[i][0]), int(r.raw[i][1]), int(r.raw[i][2]));
        if (m < 0 || size_t(n + m) >= size) return -1;
        n += m;
    }
    return n;
}
