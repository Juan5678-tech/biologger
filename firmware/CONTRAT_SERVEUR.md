# Contrat de la borne
Le serveur n'est pas inclus. Il doit accepter des objets JSON individuels.

GET /time -> HTTP 200, {"epoch": 1800000000}

POST /alert -> HTTP 2xx uniquement après stockage durable :
{"tagId":"BT_123456","eventId":"BT_123456-1800000000",
 "alertType":"LOW_ACTIVITY","timestamp":1800000000,"vedba24h":0.039,
 "baselineVedba":0.05,"thresholdRatio":0.8,"coverage":1.0,"windowHours":24}

POST /batch -> un rapport quotidien par requête (malgré le nom historique de la route).
Le rapport ne contient QUE ces champs (exemple réel produit par le code, valeurs fictives) :
{"id":"BT_3C8E15","time":1797294643,"gps":{"lat":50.565001,"lon":4.695196,"t":1797294641},
 "vedba":0.0298,"battery":4.09,"contacts":[["BT_5B07D4",-68,64],["BT_A1E9C3",-79,56]]}
- id : ID du tag d'origine (conservé lors d'un relais BLE).
- time : heure UTC de création du rapport (s depuis 1970), vers 00:30 UTC ; le rapport
  couvre les 24 h précédentes. Clé de déduplication : id + time (stable entre les renvois).
- gps : dernière position {lat, lon en degrés, 6 décimales ; t = heure UTC du fix}, ou null.
- vedba : VeDBA moyenne des 24 h (g, 4 décimales), ou null.
- battery : tension de la pile (V, 2 décimales, facteur de calibration 1,0), ou null.
- contacts : [[ID de l'autre tag, RSSI max en dBm, nombre d'annonces reçues], ...], 32 au plus.
Taille mesurée sur le JSON produit : 133 à 175 octets pour 0 à 2 contacts, 936 octets au
maximum (32 contacts), en-têtes HTTP non comptés.
Ne sont plus envoyés : eventId, recordType, utcDay, baselineVedba, validBursts,
batteryCalibrated, gpsValid (redondant avec gps:null). Ils restent dans le tag (alerte).
Les contacts sont des réceptions BLE, pas une preuve de contact physique ni de
transmission du virus. La position peut être ancienne : lire gps.t.
Le relais BLE ne transfère que ces rapports quotidiens, pas les XYZ bruts. Le tag
relais garde les rapports dans sa file NVS jusqu'à l'acquittement HTTP 2xx.
Dédupliquer les alertes par eventId et les rapports par id + time. Un 2xx sans stockage durable perdrait
l'événement puisque le tag considère la transmission acquittée.
