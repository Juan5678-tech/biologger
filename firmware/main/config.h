#pragma once
#include "driver/gpio.h"
#include "sdkconfig.h"
#include <stdint.h>
// WildFi REV7 : brochage repris du projet. Aucun profil banc/test.
namespace cfg {
    constexpr gpio_num_t SDA=GPIO_NUM_21,SCL=GPIO_NUM_22;
    constexpr gpio_num_t SENSOR_POWER=GPIO_NUM_19,MEMORY_POWER=GPIO_NUM_18;
    constexpr gpio_num_t GPS_ENABLE=GPIO_NUM_4,GPS_BACKUP=GPIO_NUM_27;
    constexpr gpio_num_t GPS_RX=GPIO_NUM_9,GPS_TX=GPIO_NUM_10;
    constexpr gpio_num_t LED_RED=GPIO_NUM_23,LED_GREEN=GPIO_NUM_2;
    // Fréquence native du BMI270 : 12,5 Hz, supérieure au minimum de 10 Hz.
    constexpr int SAMPLE_HZ_X10 = 125;
    // Acquisition : 125 echantillons a 12,5 Hz.
    constexpr int SAMPLE_COUNT = 125;
    constexpr float SAMPLE_HZ = 12.5f;

    // Retrait de la composante statique sur deux secondes.
    constexpr int STATIC_WINDOW = 25;

    // Une acquisition toutes les BURST_PERIOD_S secondes, alignee sur l'UTC
    // (menuconfig). Ancienne valeur : 240 s. Profil 6 mois : 600 s.
    constexpr uint32_t BURST_PERIOD_S = CONFIG_BOARTAG_BURST_PERIOD_S;

    // Attente de remplissage FIFO : 10 s + marge de 540 ms, en LIGHT SLEEP
    // (le BMI270 remplit sa FIFO seul). Seuls SAMPLE_COUNT echantillons sont traites.
    constexpr uint32_t BURST_WAIT_MS = 10540;

    // Nombre de rafales attendu avec cette configuration.
    constexpr uint32_t BURSTS_PER_HOUR = 3600U / BURST_PERIOD_S;
    constexpr uint32_t BURSTS_PER_DAY = 86400U / BURST_PERIOD_S;

    // Qualité minimale proposée :
    // au moins 75 % des rafales dans CHAQUE heure, et 80 % sur 24 h.
    // Les divisions arrondissent au supérieur.
    constexpr uint32_t MIN_BURSTS_PER_HOUR =
    (BURSTS_PER_HOUR * 3U + 3U) / 4U;

    constexpr uint32_t MIN_BURSTS_PER_DAY =
    (BURSTS_PER_DAY * 4U + 4U) / 5U;

 static_assert(
    SAMPLE_HZ_X10 >= 100,
    "Frequence inferieure au minimum de 10 Hz"
 );

 static_assert(
    3600U % BURST_PERIOD_S == 0,
    "La periode doit diviser exactement une heure"
 );

 static_assert(
    STATIC_WINDOW < SAMPLE_COUNT,
    "La fenetre statique doit etre plus courte que la rafale"
 );
    // Ancienne valeur : 100 s. Profil 6 mois : 60 s (menuconfig).
    constexpr uint32_t GPS_TIMEOUT_MS=CONFIG_BOARTAG_GPS_TIMEOUT_S*1000U;
    constexpr uint32_t NETWORK_BUDGET_MS=20000;
    constexpr int WIFI_SEND_LOCAL_HOUR=9; // Envoi quotidien a partir de 09:00, heure de Bruxelles.
    // Créneaux BLE synchronisés sur l'UTC (menuconfig). Tous les tags ouvrent
    // le même créneau : annonce ET scan simultanés pendant BLE_WINDOW_MS.
    // Ancien comportement : annonce 2-3 s + scan 0,3-0,5 s toutes les ~36 s.
    constexpr uint32_t BLE_START_JITTER_MAX_MS=CONFIG_BOARTAG_BLE_START_JITTER_MAX_MS;
    constexpr uint32_t BLE_SLOT_PERIOD_S=CONFIG_BOARTAG_BLE_SLOT_PERIOD_S;
    constexpr uint32_t BLE_WINDOW_MS=CONFIG_BOARTAG_BLE_WINDOW_MS;
    constexpr uint32_t BLE_ADV_INTERVAL_MIN_MS=CONFIG_BOARTAG_BLE_ADV_INTERVAL_MIN_MS;
    constexpr uint32_t BLE_ADV_INTERVAL_MAX_MS=CONFIG_BOARTAG_BLE_ADV_INTERVAL_MAX_MS;
    constexpr uint32_t BLE_SCAN_INTERVAL_UNITS=160; // 100 ms.
    constexpr uint32_t BLE_SCAN_WINDOW_UNITS=160;    // Fenêtres de 100 ms.
    // Réveil visé : frontière UTC + WAKE_OFFSET_S. Les réveils de créneau BLE
    // sont avancés de BLE_EARLY_S pour absorber la dérive de l'horloge de veille,
    // puis le tag attend en light sleep le début exact du créneau.
    constexpr uint32_t WAKE_OFFSET_S=5;
    constexpr uint32_t BLE_EARLY_S=(BURST_PERIOD_S/40U)>5U?(BURST_PERIOD_S/40U):5U;
    constexpr uint32_t BLE_TRANSFER_TIMEOUT_MS=CONFIG_BOARTAG_BLE_TRANSFER_TIMEOUT_MS;
    // ANSMANN 1300-0015 : Li-ion 16340, 3,6 V / 850 mAh, min. fabricant 800 mAh.
    constexpr float BATTERY_NOMINAL_V=3.6f;
    constexpr unsigned BATTERY_NOMINAL_MAH=850,BATTERY_MIN_MAH=800;
    constexpr float BATTERY_DIVIDER=(4.7f+10.0f)/10.0f;
    constexpr float BATTERY_CAL_FACTOR=1.0f;
    // Choix logiciels PRUDENTS, non seuils fabricant : tenir compte du LDO 3,3 V.
    constexpr float BATTERY_RF_OFF_V=3.50f,BATTERY_RF_ON_V=3.65f;
    constexpr float BATTERY_STOP_V=3.30f;
    constexpr unsigned DAILY_QUEUE=180,RELAY_QUEUE=180,MAX_CONTACTS=32;
    constexpr int64_t MIN_UTC=1700000000LL,MAX_UTC=4102444800LL;
    static_assert(SAMPLE_HZ>=10.0f,"Minimum cahier des charges : 10 Hz");
    static_assert(BLE_ADV_INTERVAL_MIN_MS<=BLE_ADV_INTERVAL_MAX_MS,
        "L'intervalle minimal d'annonce doit etre <= a l'intervalle maximal");
    static_assert(BLE_SLOT_PERIOD_S%BURST_PERIOD_S==0,
        "Le creneau BLE doit tomber sur un reveil de rafale");
    static_assert(86400U%BLE_SLOT_PERIOD_S==0,
        "La periode BLE doit diviser exactement une journee");
    static_assert(WAKE_OFFSET_S+BLE_EARLY_S<BURST_PERIOD_S/2U,
        "Decalages de reveil incompatibles avec la periode de rafale");
}
