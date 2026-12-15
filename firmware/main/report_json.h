#pragma once
#include "platform.h"
// Rapport quotidien envoyé à la borne (POST /batch). Il ne contient QUE :
//   id       : identifiant du tag d'origine (conservé lors d'un relais BLE)
//   time     : heure UTC de création du rapport (s depuis 1970)
//   gps      : dernière position {lat, lon, t} ou null si aucun fix
//   vedba    : VeDBA moyenne des 24 h écoulées (g) ou null
//   battery  : tension de la pile (V) ou null
//   contacts : [[id, rssi dBm, nombre d'annonces reçues], ...]
// Renvoie une chaîne à libérer avec cJSON_free(), ou nullptr en cas d'erreur.
char *dailyReportJson(const DailyReport &report,uint32_t originId);
