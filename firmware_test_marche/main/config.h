#pragma once
// Firmware de TEST "marche" (WildFi REV7). Ce n'est PAS le firmware terrain :
// GPS et accelerometre tournent en continu pour enregistrer une vraie marche.
// Brochage identique au firmware terrain (firmware/main/config.h).
#include "driver/gpio.h"
#include <stdint.h>

namespace cfg {
    constexpr gpio_num_t SDA=GPIO_NUM_21,SCL=GPIO_NUM_22;
    constexpr gpio_num_t SENSOR_POWER=GPIO_NUM_19,MEMORY_POWER=GPIO_NUM_18;
    constexpr gpio_num_t GPS_ENABLE=GPIO_NUM_4,GPS_BACKUP=GPIO_NUM_27;
    constexpr gpio_num_t GPS_RX=GPIO_NUM_9,GPS_TX=GPIO_NUM_10;
    constexpr gpio_num_t LED_RED=GPIO_NUM_23,LED_GREEN=GPIO_NUM_2;

    // Accelerometre : memes reglages que le firmware terrain (12,5 Hz, +-4 g),
    // pour que le VeDBA soit comparable. 8192 LSB/g a +-4 g.
    constexpr float ACC_HZ = 12.5f;
    constexpr float ACC_LSB_PER_G = 8192.0f;
    // Retrait de la gravite : moyenne glissante de 25 points (2 s), comme le terrain.
    constexpr int STATIC_WINDOW = 25;
    // Lecture de la FIFO du BMI270 toutes les 200 ms (FIFO 2 ko = ~27 s de marge).
    constexpr uint32_t FIFO_POLL_MS = 200;

    // GPS L70 : sortie NMEA native a 1 Hz. Un enregistrement par trame RMC.
    // Sans GPS (antenne masquee, module muet), un enregistrement par seconde
    // quand meme, pour garder l'accelerometre.
    constexpr uint32_t GPS_SILENT_MS = 3000;   // au-dela : GPS considere muet
    constexpr uint32_t BAUD_PROBE_MS = 3000;   // essai d'un autre debit si aucune trame valide

    // Batterie : pont 4,7 M / 10 M sur GPIO35, lecture toutes les 10 s.
    constexpr float BATTERY_DIVIDER=(4.7f+10.0f)/10.0f;
    constexpr uint32_t BATTERY_PERIOD_MS = 10000;
    // Seuil PRUDENT repris du firmware terrain (choix logiciel, pas fabricant) :
    // sous 3,30 V l'enregistrement s'arrete et le tag passe en sommeil profond.
    constexpr float BATTERY_STOP_V = 3.30f;

    // Fenetre au demarrage pour entrer dans le menu serie (touche 'm').
    constexpr uint32_t MENU_WINDOW_MS = 5000;
    // Clignotement d'etat pendant l'enregistrement.
    constexpr uint32_t LED_PERIOD_MS = 5000, LED_ON_MS = 60;
}
