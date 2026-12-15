#pragma once
// Analyse des trames NMEA du L70 (RMC et GGA). Code sans dependance ESP-IDF :
// il est compile et teste sur PC (tools/test_pc).
#include <stdint.h>

struct Rmc {
    bool fix;          // statut 'A'
    bool timeOk;       // heure + date lisibles
    int64_t utcMs;     // epoch UTC en ms (si timeOk)
    int32_t msOfDay;   // heure de la trame en ms depuis minuit (-1 si illisible)
    double lat, lon;   // degres decimaux (si fix)
    float speedMs;     // m/s, NAN si absent
    float courseDeg;   // degres, NAN si absent
};
struct Gga {
    int32_t msOfDay;   // -1 si illisible
    int quality;       // 0 = pas de fix
    int sats;          // -1 si absent
    float hdop;        // NAN si absent
    float altM;        // altitude au-dessus du niveau moyen de la mer, NAN si absente
};

// Verifie le checksum "*hh". La ligne peut finir par \r\n.
bool nmeaChecksumOk(const char *line);
// line est modifiee (decoupage). Renvoie false si ce n'est pas la bonne trame.
bool parseRmc(char *line, Rmc &out);
bool parseGga(char *line, Gga &out);
// Jours depuis 1970-01-01 (calendrier gregorien), independant du fuseau.
int64_t daysFromCivil(int y, unsigned m, unsigned d);
