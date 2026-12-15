# Firmware de TEST « marche » — WildFi REV7 (BoarTag)

Firmware de laboratoire pour faire **une vraie marche** avec le tag (par exemple
rue du Moulin → tour du campus de Gembloux Agro-Bio Tech → retour) et récupérer
des **données mesurées** : position GPS, accélération (BMI270), VeDBA, heure UTC
et tension de pile. Les données sortent en CSV de type Movebank, puis en carte.

Ce n'est **pas** le firmware terrain (`../firmware/`), qui n'est pas modifié.
Ici, GPS et accéléromètre tournent en continu, sans BLE ni Wi-Fi : l'autonomie
est de quelques heures, pas de six mois.

## État : ce qui est testé et ce qui ne l'est pas

| Élément | État |
|---|---|
| Parseur NMEA (RMC, GGA), calcul du VeDBA, format et CRC du journal, export CSV | Testé sur PC (`tools/test_pc`, voir plus bas) |
| VeDBA identique à l'algorithme de `readBurst()` du firmware terrain | Vérifié sur PC (même valeur à 1e-5 g près) |
| Script PC : conversion en CSV et carte | Testé sur un **faux** export généré par le test PC (pas une vraie marche) |
| Compilation ESP-IDF 6.1.1 (cible esp32) | **Réussie** dans le conteneur cloud, sans avertissement dans le code du projet (application 249 ko sur 1,5 Mo) |
| Fonctionnement sur la carte (GPS, FIFO du BMI270, flash, LED, port série) | **Pas testé** : aucun essai sur carte n'a été fait |
| Récupération par le port série (`recuperer`) | **Pas testé** avec le vrai adaptateur |
| Fond satellite de la carte | Pas testé ici (Esri bloqué dans le conteneur) ; marche normalement depuis un PC avec Internet |
| Autonomie avec ce firmware | **Non mesurée** |

## Choix techniques

- **GPS : 1 position par seconde** (sortie native du L70, 9600 bauds, débit
  détecté automatiquement s'il a été changé). À pied (~1,3 m/s), 1 Hz donne un
  point tous les ~1,3 m : les virages du campus restent visibles. Un fix toutes
  les 10 s ferait des segments de ~13 m qui coupent les coins. Pour alléger le CSV,
  on peut toujours sous-échantillonner après coup ; l'inverse est impossible.
- **Un enregistrement = une seconde GPS** (une trame RMC). Il contient la
  position, la vitesse, le cap, le nombre de satellites, le HDOP, l'altitude, la
  pile, la moyenne x/y/z de l'accélération, le VeDBA moyen et les ~12-13
  échantillons bruts de la seconde. Sans GPS (intérieur, antenne masquée), un
  enregistrement par seconde est quand même écrit, sans position.
- **Accéléromètre : 12,5 Hz, ±4 g**, comme le firmware terrain, en continu (FIFO
  lue toutes les 200 ms). VeDBA : gravité retirée par moyenne glissante de 25
  points (2 s), même calcul que le terrain. Les 24 premiers points d'une session
  n'ont pas de VeDBA (fenêtre pas encore pleine).
- **Stockage : flash interne de l'ESP32**, partition `marche` de 2,4 Mo
  (`partitions.csv`) : 14 521 enregistrements de 176 octets, soit **≈ 4 h à 1 Hz**.
  Chaque enregistrement a un CRC. Le journal survit aux coupures et aux resets ;
  chaque démarrage ajoute une nouvelle **session** à la suite. La NAND externe
  n'est pas utilisée (pas de pilote dans le projet).
- **Export : port série** (même adaptateur que pour flasher, 115200 bauds).
  Pas de BLE/Wi-Fi, donc pas d'identifiants dans ce projet.
- **Heure** : réglée par le GPS (UTC), et écrite une fois dans la RTC externe.
  Avant le premier fix, l'heure vient de la RTC si elle est réglée.
- **Protection de la pile** : sous 3,30 V (3 lectures de suite), arrêt et sommeil
  profond. C'est le seuil prudent du firmware terrain, choisi par le logiciel et
  non donné par ANSMANN. La protection ne s'active que si une tension > 3,5 V a
  été vue, pour ne pas couper sur une alimentation de banc à 3,3 V.

### Autonomie (non mesurée)

Le tableur de mesures ponctuelles donne environ 52 mA pendant une phase GPS et
33 mA pendant une acquisition accéléro (mesures « système », CPU compris, à ne pas
additionner). Avec un GPS et un CPU allumés en continu, il faut donc s'attendre à
quelques dizaines de mA, soit **plusieurs heures** avec la pile de 850 mAh. C'est
un ordre de grandeur, pas une mesure : charger complètement la pile avant la
marche et regarder la tension dans le CSV (`tag-voltage`).

## Précautions matérielles

- Ne pas alimenter le tag à la fois par la pile et par le 3,3 V de l'adaptateur
  série. Avec la pile en place, ne relier que **TX, RX et GND** (risque de
  rétro-alimentation de la pile ou de l'adaptateur sinon). Suivre le câblage que
  vous utilisez déjà pour flasher le firmware terrain.
- Vérifier la polarité de la pile 16340 avant de la mettre.
- Pendant la marche, l'adaptateur est **débranché**.

## 1. Compiler et flasher (PC Windows, ESP-IDF 6.1.1, port COM3)

Copier le dossier `firmware_test_marche` à côté de votre projet, **pas dedans**
(par exemple `C:\BoarTag_test_marche`). Ne pas y copier le `sdkconfig` de
`C:\BoarTag_firmware` : ce projet a le sien, sans Wi-Fi. Dans le terminal ESP-IDF :

    cd C:\BoarTag_test_marche
    idf.py set-target esp32
    idf.py build
    idf.py -p COM3 flash monitor

Le premier build télécharge le pilote Bosch BMI270 v2.113.0 (Git + Internet).
Au premier démarrage, la partition `marche` contient encore des restes de
l'ancien firmware : elle est effacée automatiquement (~30 s, message à l'écran).

Pour revenir au firmware terrain plus tard : le reflasher depuis
`C:\BoarTag_firmware`. Sa table de partitions est différente, le journal de
marche sera alors écrasé : **récupérer les données avant**.

## 2. Vérifier au banc (5 minutes)

Avec `idf.py -p COM3 monitor`, une ligne d'état s'affiche toutes les 10 s :

    [s1] 120 enr., 95 avec position | fix=1 sats=8 hdop=1.10 vedba=0.012 g | pile=4012 mV | libre=14401

- `fix=1` : position valide (il faut être dehors ou près d'une fenêtre).
- `vedba` proche de 0 quand le tag est posé, plus grand quand on le secoue.
- Si `GPS muet : essai à ... bauds` revient en boucle : le L70 ne répond pas
  (alimentation GPS_ENABLE, câblage UART 9/10).
- Si `ATTENTION : BMI270 absent ou muet` : problème I2C ou rail capteurs.

Pour quitter le monitor : `Ctrl+]`.

## 3. La marche

1. Pile chargée, adaptateur débranché, tag dans la main ou fixé à l'extérieur
   d'un sac, antenne vers le ciel.
2. Allumer (ou reset) : la LED verte reste allumée 5 s (fenêtre du menu), puis
   l'enregistrement démarre tout seul.
3. **Attendre dehors, immobile, que la LED clignote en vert** (un flash toutes
   les 5 s = position GPS ; rouge = pas encore de position). La première fois,
   ou après un long arrêt, cela peut prendre plusieurs minutes.
4. Marcher. Noter l'heure de départ et d'arrivée (utile pour vérifier).
5. À l'arrivée, attendre 30 s immobile, puis rentrer.

## 4. Récupérer les données (CSV) et faire la carte

Sur le PC (Python 3 avec `pip install pyserial matplotlib numpy pillow`), le
monitor ESP-IDF étant **fermé** (il bloque COM3) :

    python tools\marche.py recuperer --port COM3

Le script tape `menu` (ce qui arrête l'enregistrement), puis `d` (export), et
enregistre tout dans `donnees_marche\` :

- `dump_AAAAMMJJ_HHMMSS.txt` : export brut, à garder tel quel (preuve des mesures) ;
- `marche_sN_movebank.csv` : une ligne par position GPS (session N) ;
- `marche_sN_complet.csv` : une ligne par seconde, avec les drapeaux de qualité ;
- `marche_sN_acc_brut.csv` : chaque échantillon du BMI270 (heure approchée à ~0,2 s).

Le résumé affiché donne, par session, la durée, le nombre de positions, la
distance brute, le HDOP médian et le VeDBA moyen. La bonne session est en
général la plus longue (chaque reset en crée une nouvelle). Ensuite :

    python tools\marche.py carte donnees_marche\marche_s1_movebank.csv

Options utiles : `--couleur vedba` (colorer le trajet par l'activité),
`--titre "..."`, `--hdop-max 5` à la conversion pour écarter les positions
douteuses. Le fond satellite est téléchargé (Esri World Imagery) et gardé dans
`tuiles_cache\`. Sans Internet : `--fond aucun`.

Effacer le journal après avoir sauvegardé les données : dans le monitor ou un
terminal série, taper `menu`, puis `e`, puis `EFFACER`.

### Menu série (115200 bauds)

| Commande | Effet |
|---|---|
| `menu` | (pendant l'enregistrement ou dans les 5 s du démarrage) arrête et ouvre le menu |
| `s` | état du journal, pile, heure |
| `d` | export CSV brut (utilisé par `recuperer`) |
| `e` puis `EFFACER` | efface tout le journal |
| `g` | démarre une nouvelle session |

## 5. Movebank

Sur movebank.org : créer une étude, puis *Upload data → GPS data* et choisir
`marche_sN_movebank.csv`. Movebank demande d'associer chaque colonne à un
attribut ; les noms des colonnes suivent ceux de Movebank pour les principales
(`timestamp`, `location-long`, `location-lat`, `individual-local-identifier`,
`tag-local-identifier`, `sensor-type`). **À vérifier à l'import** : l'attribut
exact pour `gps:satellite-count`, `gps:hdop`, `ground-speed`, `heading`,
`height-above-msl`, `tag-voltage` (en mV ici) ; `vedba-g` et `acc-mean-*-g` sont
des colonnes propres au projet, à importer comme attributs personnalisés ou à
ignorer. Les heures sont en **UTC** (format `AAAA-MM-JJ HH:MM:SS.mmm`).

## Fichiers

| Fichier | Rôle |
|---|---|
| `main/main.cpp` | menu série, boucle d'acquisition, fermeture des enregistrements |
| `main/hardware.cpp` | I2C, BMI270 en continu, UART GPS, pile, RTC (repris du firmware terrain) |
| `main/storage.cpp` | journal en flash (partition `marche`) |
| `main/nmea.cpp` | lecture des trames RMC et GGA |
| `main/record.cpp/.h` | format de 176 octets, CRC-32, ligne d'export |
| `main/vedba.h` | VeDBA sur flux continu |
| `tools/marche.py` | récupération série, conversion CSV, carte |
| `tools/test_pc/` | tests sur PC sans carte |

## Tests sur PC

    cd tools/test_pc
    g++ -std=c++17 -Wall -Wextra -I../../main test_pc.cpp ../../main/nmea.cpp ../../main/record.cpp -o test_pc
    ./test_pc
    ./test_pc dump > faux_dump.txt          # faux export (DONNÉES DE TEST)
    python ../marche.py convertir faux_dump.txt --prefixe TEST

Le faux export sert seulement à tester le script ; il ne doit pas être présenté
comme une mesure.

## Limites connues

- L'heure des échantillons bruts est reconstruite (12,5 Hz supposé, dernier
  échantillon daté à la fermeture de la seconde) : incertitude ~0,2 s.
- Le L70 sort plusieurs trames par seconde à 9600 bauds ; si un jour il est
  réglé à plus de 1 Hz, le débit série pourrait ne plus suffire.
- La distance affichée est la somme brute des segments GPS : le bruit GPS
  l'augmente un peu, surtout pendant les arrêts.
- Le journal n'est pas circulaire : quand il est plein (~4 h), l'enregistrement
  s'arrête (LED rouge fixe).
