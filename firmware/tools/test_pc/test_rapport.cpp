// Test PC : appelle la VRAIE fonction dailyReportJson() du firmware avec cJSON 1.7.19.
// Mode 1 : rapport "pire cas" (32 contacts, valeurs extrêmes) -> tailles maximales.
// Mode 2 : lit des rapports simulés (CSV sur stdin) et imprime le JSON exact envoyé.
#include "report_json.h"
#include "cJSON.h"
#include <cstdio>
#include <cstring>
#include <cmath>
#include <string>
int main(int argc,char**argv){
  if(argc>1&&!strcmp(argv[1],"worst")){
    DailyReport r{}; r.utc=4102444799LL; r.fix={true,-89.999999,-179.999999,4102444799LL};
    r.positionUtc=r.fix.utc; r.vedba=1.2345f; r.volts=4.20f; r.contacts.count=cfg::MAX_CONTACTS;
    for(unsigned i=0;i<cfg::MAX_CONTACTS;++i)r.contacts.items[i]={0xFFFFF0u+i%16,-100,65535};
    char*j=dailyReportJson(r,0xFFFFFF); printf("%s\n",j); cJSON_free(j); return 0;
  }
  // CSV : originId_hex,utc,gpsValid,lat,lon,posUtc,vedba,volts,ncontacts,(id_hex,rssi,hits)*
  char line[4096];
  while(fgets(line,sizeof line,stdin)){
    DailyReport r{}; unsigned origin; int gv; char*p=line;
    origin=strtoul(p,&p,16);++p; r.utc=strtoll(p,&p,10);++p; gv=strtol(p,&p,10);++p;
    r.fix.valid=gv; r.fix.lat=strtod(p,&p);++p; r.fix.lon=strtod(p,&p);++p;
    r.positionUtc=strtoll(p,&p,10);++p; r.fix.utc=r.positionUtc;
    r.vedba=strtof(p,&p);++p; r.volts=strtof(p,&p);++p; r.contacts.count=strtoul(p,&p,10);
    for(unsigned i=0;i<r.contacts.count;++i){++p; r.contacts.items[i].id=strtoul(p,&p,16);++p;
      r.contacts.items[i].rssi=strtol(p,&p,10);++p; r.contacts.items[i].hits=strtoul(p,&p,10);}
    char*j=dailyReportJson(r,origin); printf("%s\n",j); cJSON_free(j);
  }
}
