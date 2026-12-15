#pragma once
// Journal de marche dans la partition flash "marche" (voir partitions.csv) :
// enregistrements de 176 octets ajoutes les uns apres les autres.
#include "record.h"
#include <stdint.h>

struct StorageInfo {
    uint32_t capacity;    // nombre d'emplacements
    uint32_t used;        // emplacements ecrits (valides ou non)
    uint32_t valid;       // enregistrements dont le CRC est bon
    uint32_t corrupted;   // emplacements ecrits mais illisibles (coupure pendant une ecriture)
    uint16_t lastSession; // 0 si journal vide
};

bool storageInit(StorageInfo &info);           // parcourt le journal
bool storageAppend(const LogRecord &r);        // false si plein ou erreur flash
bool storageRead(uint32_t index, LogRecord &r);
bool storageErase(void (*progress)(unsigned percent));
const StorageInfo &storageInfo();
