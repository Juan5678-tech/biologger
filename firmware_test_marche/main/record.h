#pragma once
// Format d'un enregistrement du journal de marche (taille fixe, 176 octets).
// Code sans dependance ESP-IDF : compile et teste sur PC (tools/test_pc).
#include <stddef.h>
#include <stdint.h>

namespace rec {
constexpr uint32_t MAGIC = 0x4352414DU;   // "MARC" en little-endian
constexpr uint16_t VERSION = 1;
constexpr int MAX_RAW = 16;               // echantillons bruts gardes par enregistrement

// Bits de flags.
constexpr uint8_t F_FIX = 1u << 0;        // RMC statut A : position valide
constexpr uint8_t F_UTC = 1u << 1;        // horloge systeme connue (GPS ou RTC)
constexpr uint8_t F_GGA = 1u << 2;        // GGA de la meme seconde que la RMC
constexpr uint8_t F_RAW_CUT = 1u << 3;    // plus de MAX_RAW echantillons : surplus non garde en brut
constexpr uint8_t F_FIFO_OVF = 1u << 4;   // FIFO du BMI270 pleine : echantillons perdus
constexpr uint8_t F_IMU_ERR = 1u << 5;    // lecture I2C de l'IMU en echec
constexpr uint8_t F_GPS_SILENT = 1u << 6; // aucune trame NMEA valide depuis > 3 s

constexpr uint16_t NONE_U16 = 0xFFFF;
constexpr uint8_t NONE_U8 = 0xFF;
constexpr int16_t NONE_I16 = INT16_MIN;
}

struct LogRecord {
    uint32_t magic;
    uint16_t version;
    uint16_t session;      // numero de demarrage de l'enregistrement
    uint32_t seq;          // numero d'ordre dans la session
    uint32_t uptimeMs;     // temps depuis le demarrage, a la fermeture
    int64_t utcMs;         // horloge systeme a la fermeture (0 si inconnue)
    int64_t gpsUtcMs;      // heure de la trame RMC (0 si aucune)
    int32_t latE7, lonE7;  // degres x 1e7 (0 si pas de fix)
    uint16_t speedCms;     // cm/s (NONE_U16 si absent)
    uint16_t courseCdeg;   // centiemes de degre (NONE_U16 si absent)
    uint16_t hdopX100;     // NONE_U16 si absent
    uint8_t sats;          // NONE_U8 si absent
    uint8_t flags;
    uint16_t battMv;       // tension pile (0 si inconnue)
    int16_t altDm;         // altitude en decimetres (NONE_I16 si absente)
    float accMean[3];      // moyenne x, y, z sur la seconde (g)
    float vedbaMean;       // moyenne du VeDBA sur la seconde (g), NAN si aucun
    uint8_t nAcc;          // echantillons recus pendant la seconde
    uint8_t nVedba;        // echantillons ayant une valeur de VeDBA
    uint8_t nRaw;          // echantillons gardes dans raw
    uint8_t reserved;
    int16_t raw[rec::MAX_RAW][3]; // LSB du BMI270 (8192 LSB/g a +-4 g)
    uint32_t crc;          // CRC-32 de tout ce qui precede
};
static_assert(sizeof(LogRecord) == 176, "Format du journal modifie : changer VERSION");

uint32_t crc32(const void *data, size_t len);
void recordSeal(LogRecord &r);          // calcule le CRC
bool recordValid(const LogRecord &r);   // magic + version + CRC
bool recordBlank(const LogRecord &r);   // flash effacee (tout a 0xFF)
// Une ligne de l'export serie (sans fin de ligne). Renvoie la longueur ecrite.
int recordCsvHeader(char *buf, size_t size);
int recordCsvLine(const LogRecord &r, char *buf, size_t size);
