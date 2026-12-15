# Profil « 6 mois » du firmware terrain — budget énergie

Calcul reproductible : `python tools/budget_firmware.py`.

## 1. Cible
ANSMANN 1300-0015, 850 mAh, 183 jours :
- limite : 850 / 182,6 = **4,65 mAh/jour (194 µA)** ;
- avec 20 % de réserve : 680 / 182,6 = **3,72 mAh/jour (155 µA)**.

## 2. Ce que montre le budget actuel
Courants **mesurés** (feuille « Mesures » de `Budget_energie_Boartag.xlsx`, moyenne de 3 lectures) :
CPU éveillé 28,7 mA ; Acc + VeDBA 32,7 mA ; GPS 52,0 mA ; scan BLE 104,3 mA ;
annonce BLE 80,7 mA ; écriture NVS 59,7 mA ; Wi-Fi 26–30 mA ; veille profonde 0 (sous la résolution).

Avec les durées tirées du code d'origine, le firmware consomme environ **254 mAh/jour**
(≈ 10,6 mA en moyenne), soit **3 jours** d'autonomie. Les postes :

| Poste (code d'origine) | Temps éveillé / jour | Charge estimée |
|---|---|---|
| Cycle BLE toutes les ~36 s (≈ 2 260 fois/j) : attente aléatoire 0–5 s CPU éveillé, LED 300 ms, init NimBLE, annonce 2–3 s, scan 0,3–0,5 s | ≈ 4 h | ≈ 218 mAh/j (86 %) |
| Rafale VeDBA toutes les 240 s : CPU éveillé pendant les 10,5 s de remplissage FIFO | ≈ 1 h | ≈ 34 mAh/j (14 %) |
| GPS 1×/j (jusqu'à 100 s) | ≤ 100 s | ≤ 1,4 mAh/j |
| Wi-Fi 1×/j, même sans borne | ≈ 8 s | ≈ 0,06 mAh/j |

Conclusion : le dépassement vient du **temps passé CPU éveillé**, pas d'un composant en
particulier. Avec ~29 mA dès que l'ESP32 est éveillé, le budget de 3,72 mAh/j ne laisse
qu'environ **7–8 minutes d'éveil par jour** au total.

## 3. Modifications appliquées (profil par défaut)
| # | Modification | Fichier | Effet sur les objectifs scientifiques |
|---|---|---|---|
| 1 | Rafale : light sleep pendant le remplissage FIFO (au lieu d'une attente CPU éveillé) | `hardware.cpp` | Aucun : mêmes 125 échantillons à 12,5 Hz, ±4 g, même VeDBA |
| 2 | Plus de clignotement LED de 300 ms à chaque réveil (seulement au démarrage) | `main.cpp` | Aucun |
| 3 | Rafale toutes les **600 s** au lieu de 240 s (réglable `BOARTAG_BURST_PERIOD_S`) | `config.h`, Kconfig | VeDBA échantillonnée 6×/h au lieu de 15×/h. Critères 75 %/h et 80 %/24 h conservés en proportion (≥ 5/6 par heure, ≥ 116/144 par jour au lieu de 12/15 et 288/360). La référence santé repart à zéro (version d'état 3). |
| 4 | BLE : **un créneau synchronisé sur l'UTC par heure**, annonce + scan simultanés pendant 2 s (réglable `BOARTAG_BLE_SLOT_PERIOD_S`, `BOARTAG_BLE_WINDOW_MS`) au lieu d'un cycle non synchronisé toutes les ~36 s | `ble.cpp`, `main.cpp` | **Proximité intertags : instantané horaire de 2 s** au lieu d'un échantillonnage quasi continu. Un contact plus court qu'une heure peut être manqué. |
| 5 | Réveils alignés sur l'UTC (frontière + 5 s), réveil de créneau BLE avancé puis attente en light sleep ; lecture des centièmes de seconde du RV-8803 | `main.cpp`, `hardware.cpp` | Nécessaire au point 4 |
| 6 | Wi-Fi quotidien seulement si la balise de la borne vient d'être entendue | `main.cpp` | Aucun en pratique (sans borne, l'envoi échoue de toute façon). Le rapport part au premier créneau horaire où la borne est vue après 9 h. |
| 7 | Délai GPS 100 s → **60 s** (`BOARTAG_GPS_TIMEOUT_S`) | `config.h` | Un peu moins de fixes dans les conditions difficiles (couvert dense, animal couché) |
| 8 | `GPS_BACKUP` n'est plus forcé à 0 au démarrage (risque de perte des éphémérides) | `hardware.cpp` | Fix plus rapide attendu (démarrage à chaud), à vérifier |
| 9 | Sans UTC : tentative GPS de démarrage une fois par heure (ancienne logique : tous les 100 réveils) | `main.cpp` | Aucun |
| 10 | Rapport quotidien réduit à id, heure, GPS, VeDBA, batterie, contacts ; alerte LOW_ACTIVITY plus envoyée (calcul interne conservé) | `report_json.cpp`, `main.cpp` | La baisse d'activité n'est plus signalée au serveur ; elle doit être déduite des VeDBA quotidiennes reçues |

## 4. Estimation après modification
Les durées de démarrage, le courant de light sleep et le courant de veille profonde ne sont
**pas mesurés** : le tableau en donne la sensibilité.

| Veille profonde (hyp.) | GPS 30 s/j | GPS 60 s/j (pire cas) |
|---|---|---|
| 10 µA | 3,01 mAh/j → 226 j | 3,45 mAh/j → 197 j |
| 30 µA | 3,48 mAh/j → 195 j | 3,92 mAh/j → 174 j |
| 50 µA | 3,95 mAh/j → 172 j | 4,39 mAh/j → 155 j |

(jours calculés sur 80 % de 850 mAh). Le firmware ayant un délai GPS de 60 s, la
colonne de référence est « GPS 60 s » : 3,5 à 4,4 mAh/j, soit 155 à 197 jours. La
limite de 4,65 mAh/j est tenue dans tous les cas du tableau ; la cible de 3,72 mAh/j
(20 % de réserve) ne l'est que si la veille reste sous ~20 µA (~30 µA si le fix prend 30 s). **Six mois ne sont pas démontrés** : il faut
d'abord mesurer la veille profonde avec un instrument de résolution µA.

Variantes (même script) : garder la rafale à 240 s donne 4,2–5,5 mAh/j (123–162 j) ;
un créneau BLE toutes les 30 min donne 4,6–5,9 mAh/j (115–149 j).

## 5. Incohérences relevées (non corrigées)
- `Hypothèses!B5` = 2 000 mAh dans le tableur, alors que la pile est de 850 mAh. Le seuil
  3,72 mAh/j (`B9`) correspond bien à 850 mAh × 80 %, mais les colonnes « Autonomie »
  et « Tient la durée ? » sont calculées avec 2 000 mAh.
- Les lectures ont des pas de ~2–4 mA et la veille profonde vaut 0 : l'instrument n'a pas
  la résolution pour la veille. Ce sont des lectures ponctuelles, pas des charges intégrées
  par phase (méthode PowerBench / `analyse_trace.py`).
- Le scénario A du tableur (Acc 10 s/15 min, scan 20 s/h…) ne correspond pas au firmware
  d'origine (10 s/4 min, cycle BLE toutes les ~36 s).
- Le contexte du projet décrit un BLE « scan passif à 100 ms, annonce entre 1 et 1,1 s »,
  alors que le code fait annonce 2–3 s (intervalle 200–300 ms) puis scan 0,3–0,5 s.
- PowerBench mesure l'IMU à 25 Hz ; le terrain est à 12,5 Hz. L'effet est probablement
  faible (le coût vient du CPU éveillé), mais c'est une supposition.
- `ble.cpp` lance `ble_gap_connect()` pendant un scan actif ; NimBLE refuse normalement une
  connexion tant que la découverte est active (`BLE_HS_EBUSY`), donc le relais entre tags
  n'aboutit probablement pas. À vérifier sur carte ; non modifié ici.
