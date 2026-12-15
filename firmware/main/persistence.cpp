#include "persistence.h"
#include "nvs.h"
#include "nvs_flash.h"
#include "esp_crc.h"
#include "esp_log.h"
#include <cstdio>
#include <cstring>
static nvs_handle_t handle;
template<class T>struct Envelope{uint32_t version,crc;
    T payload;
};
template<class T>static bool save(const char *key,const T &payload){
    Envelope<T> e{};
    e.version=1;
    e.payload=payload;
    e.crc=esp_crc32_le(0,reinterpret_cast<const uint8_t*>(&e.payload),sizeof(T));
    return nvs_set_blob(handle,key,&e,sizeof(e))==ESP_OK&&nvs_commit(handle)==ESP_OK;
}
template<class T>static bool load(const char *key,T &payload){
    Envelope<T> e{};
    size_t n=sizeof(e);
    if(nvs_get_blob(handle,key,&e,&n)!=ESP_OK||n!=sizeof(e)||e.version!=1)return false;
    if(e.crc!=esp_crc32_le(0,reinterpret_cast<const uint8_t*>(&e.payload),sizeof(T)))return false;
    payload=e.payload;
    return true;
}
void storeInit(){
    // Ne JAMAIS effacer automatiquement une NVS pleine/corrompue : elle peut contenir des rapports non transmis.
    ESP_ERROR_CHECK(nvs_flash_init());
    ESP_ERROR_CHECK(nvs_open("boartag_v1",NVS_READWRITE,&handle));
}
bool stateLoad(AppState &s){return load("state",s)&&s.version==1;
}
bool stateSave(const AppState &s){return save("state",s);
}
bool dailyGet(unsigned slot,DailyReport &r){
    if(slot>=cfg::DAILY_QUEUE)return false;
    char key[12];
    snprintf(key,sizeof(key),"d%03u",slot);
    return load(key,r)&&r.version==1;
}
bool dailySave(const DailyReport &r){
    unsigned slot=r.id%cfg::DAILY_QUEUE;
    char key[12];
    snprintf(key,sizeof(key),"d%03u",slot);
    DailyReport previous{};
    nvs_type_t type{};
    const bool keyExists=nvs_find_key(handle,key,&type)==ESP_OK;
    const bool previousValid=dailyGet(slot,previous);
    if(keyExists&&!previousValid){
        ESP_LOGE("store","Slot journalier invalide: record preserve");
        return false;
    }
    if(previousValid&&previous.id!=r.id){
        ESP_LOGE("store","File journaliere pleine: record non ecrase");
        return false;
    }
    return save(key,r);
}
bool dailyRemove(unsigned slot){
    if(slot>=cfg::DAILY_QUEUE)return false;
    char key[12];
    snprintf(key,sizeof(key),"d%03u",slot);
    return nvs_erase_key(handle,key)==ESP_OK&&nvs_commit(handle)==ESP_OK;
}
bool relayGet(unsigned slot,RelayedReport &r){
    if(slot>=cfg::RELAY_QUEUE)return false;
    char key[12];
    snprintf(key,sizeof(key),"r%03u",slot);
    return load(key,r)&&r.report.version==1&&r.originId<=0xFFFFFFU
        &&r.report.contacts.count<=cfg::MAX_CONTACTS;
}
bool relaySave(const RelayedReport &r){
    if(r.report.version!=1||r.originId>0xFFFFFFU||r.report.contacts.count>cfg::MAX_CONTACTS)return false;
    unsigned freeSlot=cfg::RELAY_QUEUE;
    for(unsigned slot=0;slot<cfg::RELAY_QUEUE;++slot){
        RelayedReport previous{};
        if(relayGet(slot,previous)){
            if(previous.originId==r.originId&&previous.report.id==r.report.id)return true;
        }else if(freeSlot==cfg::RELAY_QUEUE){
            char key[12];
            snprintf(key,sizeof(key),"r%03u",slot);
            nvs_type_t type{};
            if(nvs_find_key(handle,key,&type)==ESP_ERR_NVS_NOT_FOUND)freeSlot=slot;
        }
    }
    if(freeSlot==cfg::RELAY_QUEUE){
        ESP_LOGE("store","File de relais pleine: rapport refuse");
        return false;
    }
    char key[12];
    snprintf(key,sizeof(key),"r%03u",freeSlot);
    return save(key,r);
}
bool relayRemove(unsigned slot){
    if(slot>=cfg::RELAY_QUEUE)return false;
    char key[12];
    snprintf(key,sizeof(key),"r%03u",slot);
    return nvs_erase_key(handle,key)==ESP_OK&&nvs_commit(handle)==ESP_OK;
}
