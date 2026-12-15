# BoarTag — firmware autonome à cycles BLE

## Nature de cette livraison
Firmware ESP-IDF BoarTag révisé pour l'acquisition par rafales et le relais de
rapports quotidiens entre tags. Le code conserve l'organisation du projet.
Cette version n'a pas encore été compilée avec ESP-IDF ni exécutée sur la carte;
elle ne constitue pas encore un binaire validé à flasher.

Le seul code tiers hors ESP-IDF est le pilote Bosch BMI270 v2.113.0 : il est
récupéré automatiquement par CMake depuis le dépôt officiel au premier build.
Git et Internet sont donc nécessaires à la première configuration. Ce pilote et
sa licence BSD-3-Clause se trouvent dans son dépôt; ils ne sont pas embarqués dans
l'archive. Ce n'est pas une distribution hors ligne de la toolchain ou d'ESP-IDF.

## Compilation et paramètres de borne
Cible ESP32-PICO-D4 / ESP32, ESP-IDF 6.1.1 (version fixée dans dependencies.lock).
Installer et activer ESP-IDF, puis dans le dossier `firmware/` :

    idf.py set-target esp32
    idf.py menuconfig
    idf.py build

Dans « BoarTag - station Wi-Fi », régler le SSID, le mot de passe et l'URL de base
sans slash final. Les paramètres locaux sont enregistrés dans `sdkconfig`, ignoré
par Git; ne pas publier ce fichier, car il peut contenir les identifiants Wi-Fi.
Après compilation réussie et vérification du matériel :

    idf.py -p PORT flash monitor

L'ancien format NVS n'est pas importé : nouvelle clé boartag_v1. Ne pas effacer
l'ancienne mémoire sans sauvegarde. Le firmware n'efface jamais automatiquement
une NVS pleine ou invalide : il s'arrête plutôt que perdre les données.

## Fonctionnement
- Profil « 6 mois » (voir firmware/BUDGET_6_MOIS.md) : un réveil par période de rafale,
  aligné sur l'UTC quand l'heure est connue. Deep sleep entre deux réveils.
- Accéléromètre : 12,5 Hz, ±4 g, 125 échantillons (10 s) toutes les 600 s par défaut
  (`BOARTAG_BURST_PERIOD_S`, ancienne valeur 240 s). L'ESP32 est en light sleep
  pendant le remplissage de la FIFO. Le BMI270 reste arrêté entre les rafales.
- BLE : un créneau synchronisé sur l'UTC toutes les 3600 s par défaut
  (`BOARTAG_BLE_SLOT_PERIOD_S`). Tous les tags annoncent (intervalle 200–300 ms) et
  scannent en passif simultanément pendant 2 s (`BOARTAG_BLE_WINDOW_MS`). Si le
  contrôleur refuse le mode simultané, repli : ordre annonce/scan tiré au sort.
  Sans heure UTC, le créneau n'est pas synchronisé.
- Une connexion GATT engagée peut se poursuivre jusqu'à 20 s pour terminer un échange
  de rapports.
- Le tag à ID inférieur initie la connexion; les deux tags échangent leurs rapports
  quotidiens en attente par GATT. À vérifier sur carte : la connexion est lancée
  pendant un scan actif, ce que NimBLE refuse normalement (BLE_HS_EBUSY) ; le relais
  entre tags n'a donc peut-être jamais lieu en pratique.
- Un rapport est acquitté chez l'émetteur seulement après l'enregistrement durable
  dans la file de relais du récepteur. Les tags gardent ainsi le rapport si la file
  du voisin est pleine ou si la liaison s'interrompt.
- Le transfert BLE ne porte que sur les rapports journaliers déjà créés; les 125
  échantillons XYZ ne sont pas sauvegardés par cette application.
- Format d'annonce fabricant 0xFFFF/BT/ID24; la borne utilise 0xFFFF/BS/ID24.
  0xFFFF est réservé aux essais; choisir un identifiant fabricant adapté avant
  commercialisation. La radio ne garantit pas la réception de chaque annonce.
- VeDBA : retrait de la gravité par moyenne glissante sur 25 points (2 s), puis
  moyenne des normes dynamiques; les 24 premiers points de chaque rafale sont exclus.
- Aucune valeur nulle fabriquée lors d'une rafale manquée ou invalide.
- GPS L70 : UART GPIO9/10, détection de débit, échéance globale de 60 s (ancienne : 100 s),
  alimentation coupée ensuite. Une tentative quotidienne après 00:30 UTC.
- En absence d'heure : une tentative GPS au démarrage puis au plus une par heure,
  avec essai de synchronisation de la borne en repli. Pas de décision santé sans UTC.
- Lecture RV-8803 au démarrage avec contrôle du drapeau de perte de validité V2F.
  Synchronisation système/RTC après GPS; accès système UTC ensuite.
- Rapport de la journée précédente après 00:30 UTC; position GPS datée séparément.
- GPS/Wi-Fi bloquants dans la tâche principale mais bornés; NimBLE reste une tâche
  séparée. Un contrôle peut être retardé par une opération en cours (≤ 60 s pour le GPS).
- Les résumés utilisent NVS interne; la NAND externe n'est pas exploitée.

## Référence et détection d'activité (calcul interne, rien n'est envoyé)
Le détecteur reste calculé dans le tag, mais aucune alerte n'est transmise au serveur.
48 h exclues à partir de la première UTC fiable, puis 7 journées UTC complètes
VALIDES pour constituer une référence fixe. Le délai réel peut dépasser 9 jours.
Chaque jour/fenêtre doit contenir >=80 % des rafales et >=75 % par heure
(soit 116/144 et 5/6 avec la période de 600 s ; 288/360 et 12/15 avec 240 s).
Les moyennes horaires ont un poids égal. Contrôle à chaque clôture d'heure sur
les 24 dernières heures complètes. VeDBA_24h <=0,80*référence déclenche LOW_ACTIVITY.
Pas d'attente supplémentaire. La comparaison ODBA/VeDBA justifie une approche
relative, pas un diagnostic viral ni un seuil universel en g.
Réarmement après une fenêtre valide >0,90*référence : hystérésis logicielle proposée.
La référence ne s'adapte pas à une baisse prolongée. La période de référence doit
correspondre à un animal présumé sain; le firmware ne peut pas le certifier.
Un épisode détecté reste uniquement dans l'état interne du tag (NVS) ; il n'est ni
envoyé au serveur ni inclus dans le rapport quotidien.

## Persistance et transmission
État et référence conservés en RTC RAM entre les cycles de deep sleep et sauvegardés
en NVS chaque heure, version + CRC32. Un redémarrage complet restaure
le dernier point de contrôle valide. File locale de 180 rapports et file relais de
180 rapports, sans écrasement d'un rapport non acquitté.
Les contacts BLE sont conservés en RTC RAM entre les cycles; un redémarrage complet
peut les faire perdre.
Aucune alerte n'est envoyée. Une réponse 2xx vaut acquittement; le
serveur doit stocker durablement avant de répondre et dédupliquer les
rapports par id + time. Le rapport quotidien ne contient que id, time, gps, vedba,
battery et contacts (voir firmware/CONTRAT_SERVEUR.md et firmware/main/report_json.cpp).
Le relais peut transmettre
les rapports en attente vers un autre tag. Une session Wi-Fi quotidienne; les échecs
sont repris au cycle quotidien suivant. Le Wi-Fi n'est allumé que si la balise de
la borne a été entendue au créneau BLE. Wi-Fi coupé en fin de session. Budget vérifié entre requêtes : une requête
en cours peut dépasser le budget restant de son propre timeout de 3 secondes.
HTTP local non chiffré comme dans le projet initial : ne pas utiliser sur un réseau
non fiable sans ajouter authentification et TLS. Le CRC32 n'est pas une signature.

## Batterie — ANSMANN 1300-0015
Li-ion rechargeable 16340/RCR123, 3,6 V nominal, 850 mAh typique, 800 mAh minimum,
protection intégrée. Aucun chargeur n'est piloté par ce firmware.
Brochage et LDO repris du dossier; ne pas raccorder l'accumulateur directement
sur le rail 3,3 V ni charger sur le terrain sans vérifier le circuit SPV1050 présent.
Seuils logiciels provisoires, prudents pour un rail LDO 3,3 V :
- désactivation GPS/Wi-Fi sous 3,50 V;
- réactivation au-dessus de 3,65 V (démarrage autorisé à partir de 3,50 V);
- sauvegarde puis sommeil de sécurité à 3,30 V et moins.
Ce ne sont PAS les seuils fabricant de décharge profonde de l'accumulateur.
BLE, GPS et Wi-Fi sont arrêtés avant le deep sleep. Mesure batterie à chaque réveil,
ADC1 GPIO35, pont 4,7 M / 10 M, facteur 1,47. La veille profonde conserve la
configuration RTC requise pour le prochain cycle.
Calibration eFuse requise pour autoriser GPS/Wi-Fi; pas de Vref inventée si absente.
Si la mesure est indisponible : avertissement, pas de pourcentage fictif; BLE et
acquisition continuent, GPS/Wi-Fi restent inhibés jusqu'à une mesure valide.
Au-delà de 2450 mV sur l'ADC, qualité hors plage de meilleure précision; la mesure
batterie est approximative et ne doit pas être interprétée comme un SOC fiable.
La mesure doit être confrontée au multimètre avant de se fier aux coupures.
Budget énergie (détail et calcul : firmware/BUDGET_6_MOIS.md, firmware/tools/budget_firmware.py) :
pour 183 jours avec 850 mAh, le courant moyen doit rester sous 194 µA (4,65 mAh/j),
ou 155 µA (3,72 mAh/j) avec 20 % de réserve. Le profil d'origine (rafale toutes les
240 s CPU éveillé, cycle BLE toutes les ~36 s) était estimé à environ 254 mAh/j, soit
3 jours. Le profil 6 mois actuel est estimé à 3,5–4,4 mAh/j, soit 155 à 197 jours,
avec un GPS qui atteint chaque jour son délai maximal de 60 s, selon le courant de
veille profonde (10 à 50 µA, NON mesuré). Avec un fix en 30 s : 3,0–3,9 mAh/j.
Ces chiffres combinent des courants lus au multimètre (résolution de quelques mA) et
des durées supposées : six mois ne sont pas démontrés. Mesurer la veille profonde et
intégrer les phases avec un analyseur adapté avant tout déploiement.

## Périmètre explicite
Implémentés : acquisition, VeDBA, référence (calcul interne, alerte non envoyée), cycles BLE/GATT
de relais pour les rapports quotidiens, contacts, GPS, RTC, mesure batterie, files
NVS et transfert HTTP.
NON implémentés : enregistrement durable des XYZ bruts, chiffrement/authentification
BLE/HTTP, firmware serveur et export Movebank, estimation fiable du SOC, OTA.
Tous les tags relais doivent utiliser ce même format de firmware. Le dispositif ne
diagnostique ni PPA ni mortalité.

## Sources
- Dossier WildFi_BoarTag : brochage, interfaces et stratégie FIFO, GPIO et GPS.
- Bosch : https://github.com/boschsensortec/BMI270_SensorAPI (v2.113.0).
- Morelle et al. 2023 : DOI 10.1098/rspb.2023.1396.
- Qasem et al. 2012 : DOI 10.1371/journal.pone.0031187.
- Micro Crystal RV-8803-C7 Application Manual : 0x10 lecture seule, 0x11..0x17 horloge.
- ANSMANN : fiche 1300-0015, Li-ion type 850, minimum 800 mAh.
Les paramètres 20%/24h, 7j/48h, hystérésis et seuils électriques sont des choix
logiciels explicités, pas des résultats de validation clinique ou matérielle.
