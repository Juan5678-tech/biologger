#!/usr/bin/env python3
"""Budget energie du firmware terrain BoarTag : avant / apres le profil 6 mois.

Trois sortes de valeurs, a ne pas confondre :
  MESURE   : moyenne des 3 lectures de la feuille « Mesures » de
             Budget_energie_Boartag.xlsx (courants en mA).
  CODE     : durees tirees des constantes du firmware.
  HYPOTHESE: valeurs NON mesurees (durees de demarrage, light sleep, veille).
             A remplacer par des mesures PowerBench (BASE_LIGHT, BASE_DEEP...).

Usage : python budget_firmware.py
"""

# --- MESURE (xlsx, feuille Mesures, moyenne de 3 lectures) -----------------
I_CPU = 28.67    # « Processeur actif »
I_ACC = 32.67    # « Acc + VeDBA » (CPU eveille pendant la rafale)
I_GPS = 52.00    # « GPS fix »
I_SCAN = 104.33  # « BLE scan »
I_ADV = 80.67    # « BLE ADV »
I_NVS = 59.67    # « NVS write »
I_WIFI = 26.00   # « WiFi connect » (valeur basse, a recontroler)

# --- HYPOTHESES (non mesurees) ----------------------------------------------
T_BOOT = 0.30        # s, reveil deep sleep -> app_main + init (CPU)
T_BLE_INIT = 0.50    # s, demarrage/arret NimBLE (CPU)
T_NVS = 0.05         # s par sauvegarde NVS
I_LIGHT = 0.8        # mA, light sleep : valeur typique de la fiche ESP32, NON mesuree
I_WINDOW = I_SCAN    # mA, annonce + scan simultanes : borne par le courant de scan
T_WIFI_TRY = 8.5     # s, tentative Wi-Fi quotidienne sans borne (timeout 8 s)

# --- Batterie et cible -------------------------------------------------------
CAP_MAH = 850.0
UTILE = 0.80
JOURS = 182.625
CIBLE = CAP_MAH * UTILE / JOURS     # 3,72 mAh/jour (avec 20 % de reserve)
LIMITE = CAP_MAH / JOURS            # 4,65 mAh/jour (sans reserve)


def actuel(i_veille_ua, t_gps):
    """Firmware d'origine : cycle BLE toutes les ~36 s, rafale toutes les 240 s."""
    t_cpu = T_BOOT + 0.30 + 0.032 + 2.5 + T_BLE_INIT   # boot, LED 300 ms, ADC, jitter moyen 2,5 s
    q_cycle = t_cpu * I_CPU + 2.5 * I_ADV + 0.4 * I_SCAN  # annonce 2-3 s, scan 0,3-0,5 s
    t_cycle_eveille = t_cpu + 2.9
    t_rafale = 10.56
    n = (86400 - 360 * t_rafale) / (30 + t_cycle_eveille)   # pause 30 s
    q = n * q_cycle + 360 * t_rafale * I_ACC
    q += 24 * T_NVS * I_NVS + t_gps * I_GPS + T_WIFI_TRY * I_WIFI
    q += n * 30 * i_veille_ua / 1000
    return q / 3600, n


def propose(i_veille_ua, t_gps, periode=600, periode_ble=3600, fenetre=2.0):
    """Profil 6 mois : rafale en light sleep, creneau BLE synchronise."""
    n = 86400 / periode
    nb = 86400 / periode_ble
    q = n * ((T_BOOT + 0.032 + 0.06) * I_CPU + 10.54 * I_LIGHT)
    q += nb * (T_BLE_INIT * I_CPU + fenetre * I_WINDOW + 10 * I_LIGHT)  # 10 s d'attente moyenne en light sleep
    q += 24 * T_NVS * I_NVS + t_gps * I_GPS   # Wi-Fi seulement si borne vue : 0 en foret
    eveille = n * (T_BOOT + 10.6) + nb * (T_BLE_INIT + fenetre + 10) + t_gps
    q += (86400 - eveille) * i_veille_ua / 1000
    return q / 3600


def ligne(nom, mah):
    print(f"{nom:<52} {mah:6.2f} mAh/j  {mah / 24 * 1000:6.0f} uA  "
          f"{CAP_MAH * UTILE / mah:6.0f} j (80 %)  {CAP_MAH / mah:6.0f} j (100 %)")


if __name__ == "__main__":
    print(f"Cible : {CIBLE:.2f} mAh/j ({CIBLE / 24 * 1000:.0f} uA) avec 20 % de reserve ; "
          f"limite {LIMITE:.2f} mAh/j ({LIMITE / 24 * 1000:.0f} uA)\n")
    q, n = actuel(10, 100)
    ligne(f"ACTUEL (veille 10 uA, GPS 100 s, {n:.0f} reveils/j)", q)
    print()
    for per, ble, win in [(600, 3600, 2.0), (240, 3600, 2.0), (600, 1800, 2.0)]:
        for veille in (10, 30, 50):
            for gps in (30, 60):
                ligne(f"rafale {per} s, BLE {win:.0f} s/{ble // 60} min, veille {veille} uA, GPS {gps} s",
                      propose(veille, gps, per, ble, win))
        print()
