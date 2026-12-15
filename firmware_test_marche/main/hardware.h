#pragma once
#include <stddef.h>
#include <stdint.h>

// Brochage, bus I2C, UART du GPS, ADC de la pile, LED.
void hardwareInit();
void powerSensors(bool on);   // rail capteurs (BMI270, BME680, BMM350)
void powerGps(bool on);       // GPS_ENABLE ; GPS_BACKUP reste a 1

// BMI270 en mode continu (12,5 Hz, +-4 g, FIFO sans en-tete).
bool imuStart();
void imuStop();
// Lit les trames completes presentes dans la FIFO (6 octets = x, y, z en LSB).
// Renvoie le nombre d'echantillons (0..maxSamples), -1 si erreur I2C.
// overflow passe a true si la FIFO etait pleine (echantillons perdus).
int imuReadFifo(int16_t (*out)[3], int maxSamples, bool &overflow);

// GPS : lecture non bloquante d'octets bruts de l'UART.
int gpsRead(uint8_t *buf, size_t len, uint32_t timeoutMs);
void gpsSetBaud(int baud);

// Pile en volts (NAN si lecture ou calibration ADC indisponible).
float batteryVolts();

// RTC externe (RV-8803, adresse 0x32).
bool rtcLoad();                 // regle l'horloge systeme depuis la RTC
void rtcStore(int64_t utcSec);  // ecrit l'heure (venant du GPS) dans la RTC
int64_t utcNowMs();             // 0 si l'heure systeme n'est pas plausible
void setUtcMs(int64_t utcMs);

[[noreturn]] void deepSleepForever();
