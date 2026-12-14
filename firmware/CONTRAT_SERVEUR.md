# Contrat de la borne
Le serveur n'est pas inclus. Il doit accepter des objets JSON individuels.

GET /time -> HTTP 200, {"epoch": 1800000000}

POST /alert -> HTTP 2xx uniquement après stockage durable :
{"tagId":"BT_123456","eventId":"BT_123456-1800000000",
 "alertType":"LOW_ACTIVITY","timestamp":1800000000,"vedba24h":0.039,
 "baselineVedba":0.05,"thresholdRatio":0.8,"coverage":1.0,"windowHours":24}

POST /batch -> un objet DAILY par requête (malgré le nom historique de la route).
Champs : tagId (ID du tag d'origine, conservé lors d'un relais BLE), eventId
(tag-day-jourUTC, calculé avec l'ID d'origine), recordType="DAILY", timestamp, utcDay,
vedba, baselineVedba, validBursts, batteryVoltage, batteryCalibrated, gpsValid,
latitude, longitude, positionTimestamp, contacts[]. Les données inconnues sont null.
contacts[] : id numérique24bits, rssi, advertisements (compteur saturé à 65535).
Les contacts sont des réceptions BLE, pas une preuve de contact physique ni de
transmission du virus. La position peut être ancienne : lire positionTimestamp.
Le relais BLE ne transfère que ces rapports quotidiens, pas les XYZ bruts. Le tag
relais garde les rapports dans sa file NVS jusqu'à l'acquittement HTTP 2xx.
Dédupliquer TOUS les événements par eventId. Un 2xx sans stockage durable perdrait
l'événement puisque le tag considère la transmission acquittée.
