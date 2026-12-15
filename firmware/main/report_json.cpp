#include "report_json.h"
#include "cJSON.h"
#include <cmath>
#include <cstdio>

// Arrondi avant l'export : un float converti en double s'imprimerait sinon
// avec 17 chiffres (ex. 0.08320000022649765), ce qui gonfle le message.
static double rounded(double value,double scale){
    return std::round(value*scale)/scale;
}

// Ajoute un nombre, ou null si la valeur est inconnue (NaN).
static bool number(cJSON *object,const char *key,double value){
    return std::isfinite(value)?cJSON_AddNumberToObject(object,key,value)!=nullptr
                               :cJSON_AddNullToObject(object,key)!=nullptr;
}

static void tagName(uint32_t id,char (&out)[16]){
    snprintf(out,sizeof(out),"BT_%06lX",static_cast<unsigned long>(id&0xFFFFFFU));
}

char *dailyReportJson(const DailyReport &report,uint32_t originId){
    cJSON *object=cJSON_CreateObject();
    if(object==nullptr)return nullptr;
    bool ok=true;

    // ID et heure : ensemble, ils identifient le rapport (clé de déduplication).
    char tag[16];
    tagName(originId,tag);
    ok&=cJSON_AddStringToObject(object,"id",tag)!=nullptr;
    ok&=number(object,"time",static_cast<double>(report.utc));

    // GPS : dernière position connue et son heure (elle peut dater d'un jour précédent).
    if(report.fix.valid){
        cJSON *gps=cJSON_AddObjectToObject(object,"gps");
        ok&=gps!=nullptr;
        if(gps!=nullptr){
            ok&=number(gps,"lat",rounded(report.fix.lat,1e6)); // 1e-6 deg ~ 0,1 m
            ok&=number(gps,"lon",rounded(report.fix.lon,1e6));
            ok&=number(gps,"t",static_cast<double>(report.positionUtc));
        }
    }else{
        ok&=cJSON_AddNullToObject(object,"gps")!=nullptr;
    }

    // Activité : VeDBA moyenne (g), 4 décimales = 0,1 mg.
    ok&=number(object,"vedba",std::isfinite(report.vedba)?rounded(report.vedba,1e4):NAN);
    // Batterie : tension (V), 2 décimales = 10 mV.
    ok&=number(object,"battery",std::isfinite(report.volts)?rounded(report.volts,1e2):NAN);

    // Contacts BLE de la journée : [id, rssi, annonces]. 32 au maximum.
    cJSON *contacts=cJSON_AddArrayToObject(object,"contacts");
    ok&=contacts!=nullptr;
    for(unsigned i=0;ok&&i<report.contacts.count&&i<cfg::MAX_CONTACTS;++i){
        const Contact &c=report.contacts.items[i];
        cJSON *item=cJSON_CreateArray();
        if(item==nullptr){ok=false;break;}
        char other[16];
        tagName(c.id,other);
        cJSON_AddItemToArray(item,cJSON_CreateString(other));
        cJSON_AddItemToArray(item,cJSON_CreateNumber(c.rssi));
        cJSON_AddItemToArray(item,cJSON_CreateNumber(c.hits));
        ok&=cJSON_GetArraySize(item)==3;
        if(!cJSON_AddItemToArray(contacts,item)){cJSON_Delete(item);ok=false;}
    }

    char *json=ok?cJSON_PrintUnformatted(object):nullptr;
    cJSON_Delete(object);
    return json;
}
