#include "nmea.h"
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <cstring>

int64_t daysFromCivil(int y, unsigned m, unsigned d)
{
    // Algorithme de H. Hinnant (domaine public), valable pour tout le calendrier gregorien.
    y -= m <= 2;
    const int era = (y >= 0 ? y : y - 399) / 400;
    const unsigned yoe = unsigned(y - era * 400);
    const unsigned doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return int64_t(era) * 146097 + int64_t(doe) - 719468;
}

bool nmeaChecksumOk(const char *line)
{
    if (!line || line[0] != '$') return false;
    const char *star = strchr(line, '*');
    if (!star || !isxdigit((unsigned char)star[1]) || !isxdigit((unsigned char)star[2])) return false;
    uint8_t sum = 0;
    for (const char *p = line + 1; p < star; ++p) sum ^= uint8_t(*p);
    char hex[3] = {star[1], star[2], 0};
    return strtol(hex, nullptr, 16) == sum;
}

// Decoupe la trame (sans le checksum) en champs. Renvoie le nombre de champs.
static int split(char *line, char **fields, int maxFields)
{
    char *star = strchr(line, '*');
    if (star) *star = 0;
    int n = 1;
    fields[0] = line;
    for (char *p = line; *p; ++p) {
        if (*p == ',') {
            *p = 0;
            if (n < maxFields) fields[n++] = p + 1;
        }
    }
    return n;
}

static bool isType(const char *line, const char *type)
{
    // "$GPRMC", "$GNRMC", "$GLRMC"... : on ignore les 2 lettres de l'emetteur.
    return strlen(line) > 6 && line[0] == '$' && strncmp(line + 3, type, 3) == 0;
}

// "hhmmss" ou "hhmmss.sss" -> ms depuis minuit, -1 si invalide.
static int32_t parseTime(const char *s)
{
    if (strlen(s) < 6) return -1;
    for (int i = 0; i < 6; ++i) if (s[i] < '0' || s[i] > '9') return -1;
    const int h = (s[0] - '0') * 10 + s[1] - '0';
    const int m = (s[2] - '0') * 10 + s[3] - '0';
    const int sec = (s[4] - '0') * 10 + s[5] - '0';
    if (h > 23 || m > 59 || sec > 60) return -1;
    int ms = 0;
    if (s[6] == '.') {
        int scale = 100;
        for (const char *p = s + 7; *p && scale >= 1; ++p, scale /= 10) {
            if (*p < '0' || *p > '9') return -1;
            ms += (*p - '0') * scale;
        }
    } else if (s[6] != 0) {
        return -1;
    }
    return ((h * 60 + m) * 60 + sec) * 1000 + ms;
}

// "ddmm.mmmm" + hemisphere -> degres decimaux.
static bool parseCoord(const char *s, const char *h, bool lat, double &v)
{
    if (!*s) return false;
    char *end = nullptr;
    const double x = strtod(s, &end);
    if (end == s || *end || !std::isfinite(x) || x < 0) return false;
    const int deg = int(x / 100);
    const double mins = x - deg * 100;
    if (mins >= 60 || deg > (lat ? 90 : 180)) return false;
    if (strlen(h) != 1) return false;
    if (lat ? (h[0] != 'N' && h[0] != 'S') : (h[0] != 'E' && h[0] != 'W')) return false;
    v = deg + mins / 60.0;
    if (h[0] == 'S' || h[0] == 'W') v = -v;
    return std::fabs(v) <= (lat ? 90 : 180);
}

static float parseFloatOrNan(const char *s)
{
    if (!*s) return NAN;
    char *end = nullptr;
    const double x = strtod(s, &end);
    return (end != s && *end == 0 && std::isfinite(x)) ? float(x) : NAN;
}

bool parseRmc(char *line, Rmc &out)
{
    out = Rmc{false, false, 0, -1, 0, 0, NAN, NAN};
    if (!isType(line, "RMC") || !nmeaChecksumOk(line)) return false;
    char *f[20];
    const int n = split(line, f, 20);
    // $xxRMC,hhmmss.ss,A,llll.ll,a,yyyyy.yy,a,x.x,x.x,ddmmyy,...
    if (n < 10) return false;
    out.msOfDay = parseTime(f[1]);
    const char *date = f[9];
    bool dateOk = strlen(date) == 6;
    for (int i = 0; dateOk && i < 6; ++i) dateOk = date[i] >= '0' && date[i] <= '9';
    if (out.msOfDay >= 0 && dateOk) {
        const int d = (date[0] - '0') * 10 + date[1] - '0';
        const int m = (date[2] - '0') * 10 + date[3] - '0';
        const int y = 2000 + (date[4] - '0') * 10 + date[5] - '0';   // annees 2000-2099
        if (d >= 1 && d <= 31 && m >= 1 && m <= 12) {
            out.utcMs = daysFromCivil(y, unsigned(m), unsigned(d)) * 86400000LL + out.msOfDay;
            out.timeOk = true;
        }
    }
    if (strcmp(f[2], "A") == 0 && parseCoord(f[3], f[4], true, out.lat) &&
        parseCoord(f[5], f[6], false, out.lon)) {
        out.fix = true;
    }
    const float knots = parseFloatOrNan(f[7]);
    out.speedMs = std::isfinite(knots) ? knots * 0.514444f : NAN;
    out.courseDeg = parseFloatOrNan(f[8]);
    return true;
}

bool parseGga(char *line, Gga &out)
{
    out = Gga{-1, 0, -1, NAN, NAN};
    if (!isType(line, "GGA") || !nmeaChecksumOk(line)) return false;
    char *f[20];
    const int n = split(line, f, 20);
    // $xxGGA,hhmmss.ss,llll.ll,a,yyyyy.yy,a,q,ss,hdop,alt,M,...
    if (n < 10) return false;
    out.msOfDay = parseTime(f[1]);
    out.quality = *f[6] ? atoi(f[6]) : 0;
    out.sats = *f[7] ? atoi(f[7]) : -1;
    out.hdop = parseFloatOrNan(f[8]);
    out.altM = parseFloatOrNan(f[9]);
    return true;
}
