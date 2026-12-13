#include "platform.h"
#include "persistence.h"
#include "esp_attr.h"
#include "esp_crc.h"
#include "esp_err.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/portmacro.h"
#include "nimble/nimble_port.h"
#include "nimble/nimble_port_freertos.h"
#include "host/ble_hs.h"
#include "host/ble_gatt.h"
#include "host/util/util.h"
#include "services/gap/ble_svc_gap.h"
#include "services/gatt/ble_svc_gatt.h"
#include "os/os_mbuf.h"
#include <atomic>
#include <cstddef>
#include <cstring>

static constexpr uint16_t SERVICE_UUID=0xFDE0;
static constexpr uint16_t META_UUID=0xFDE1;
static constexpr uint16_t DATA_UUID=0xFDE2;
static constexpr uint16_t ACK_UUID=0xFDE3;
static constexpr uint16_t UPLOAD_UUID=0xFDE4;
static constexpr uint32_t WIRE_MAGIC=0x42545231U;
static constexpr uint16_t UPLOAD_MAGIC=0xB701;
static constexpr size_t UPLOAD_CHUNK=14; // Compatible avec le MTU BLE minimum (23 octets).

static uint32_t myId=0;
static uint8_t addressType=0;
static std::atomic<bool> synced{false};
static std::atomic<bool> hostExited{false};
static std::atomic<bool> clientInitiating{false};
static std::atomic<bool> linkBusy{false};
static std::atomic<uint32_t> stationSecond{0};
static portMUX_TYPE mux=portMUX_INITIALIZER_UNLOCKED;

struct Entry {uint32_t day;Contact contact;bool used;};
RTC_DATA_ATTR static Entry table[cfg::MAX_CONTACTS*2]{};

#pragma pack(push,1)
struct WireRecord {uint32_t magic,originId;DailyReport report;uint32_t crc;};
struct MetaInfo {uint8_t available,kind;uint16_t slot,size;uint32_t originId,crc;};
struct AckInfo {uint8_t kind;uint16_t slot;};
struct UploadHeader {uint16_t magic,total,offset;};
#pragma pack(pop)

static const ble_uuid16_t serviceUuid=BLE_UUID16_INIT(SERVICE_UUID);
static const ble_uuid16_t metaUuid=BLE_UUID16_INIT(META_UUID);
static const ble_uuid16_t dataUuid=BLE_UUID16_INIT(DATA_UUID);
static const ble_uuid16_t ackUuid=BLE_UUID16_INIT(ACK_UUID);
static const ble_uuid16_t uploadUuid=BLE_UUID16_INIT(UPLOAD_UUID);
static uint16_t metaHandle=0,dataHandle=0,ackHandle=0,uploadHandle=0;
static bool gattReady=false;
static bool nimbleInitialized=false,hostStarted=false;
static uint16_t currentConn=BLE_HS_CONN_HANDLE_NONE;
static WireRecord serverWire{};
static bool serverWireReady=false;
static uint16_t serverSlot=0;
static uint8_t serverKind=0;
static uint8_t uploadBuffer[sizeof(WireRecord)]{};
static uint16_t uploadExpected=0,uploadReceived=0;

static uint16_t clientMetaHandle=0,clientDataHandle=0,clientAckHandle=0,clientUploadHandle=0;
static uint16_t clientServiceStart=0,clientServiceEnd=0;
static MetaInfo remoteMeta{};
static WireRecord clientWire{};
static uint16_t pushSlot=0,pushOffset=0;
static uint8_t uploadPacket[sizeof(UploadHeader)+UPLOAD_CHUNK]{};
static bool pushing=false;

static int gap(struct ble_gap_event *e,void *arg);
static int gattAccess(uint16_t conn,uint16_t attr,struct ble_gatt_access_ctxt *ctxt,void *arg);
static int clientServiceDiscovery(uint16_t conn,const struct ble_gatt_error *error,const struct ble_gatt_svc *svc,void *arg);
static int clientCharDiscovery(uint16_t conn,const struct ble_gatt_error *error,const struct ble_gatt_chr *chr,void *arg);
static int clientReadMeta(uint16_t conn,const struct ble_gatt_error *error,struct ble_gatt_attr *attr,void *arg);
static int clientReadData(uint16_t conn,const struct ble_gatt_error *error,struct ble_gatt_attr *attr,void *arg);
static int clientWriteDone(uint16_t conn,const struct ble_gatt_error *error,struct ble_gatt_attr *attr,void *arg);
static void pushNext();

static bool registerContact(uint32_t id,int rssi){
    const int64_t utc=utcNow();
    if(!utc)return false;
    const uint32_t day=static_cast<uint32_t>(utc/86400);
    portENTER_CRITICAL(&mux);
    Entry *slot=nullptr,*old=nullptr;
    for(auto &e:table){
        if(e.used&&e.day==day&&e.contact.id==id){slot=&e;break;}
        if(!e.used&&!slot)slot=&e;
        if(e.used&&e.day<day&&(!old||e.day<old->day))old=&e;
    }
    if(slot&&slot->used&&(slot->day!=day||slot->contact.id!=id))slot=nullptr;
    if(!slot)slot=old;
    if(slot){
        if(!slot->used||slot->day!=day||slot->contact.id!=id)*slot={day,{id,static_cast<int8_t>(rssi),1},true};
        else{if(rssi>slot->contact.rssi)slot->contact.rssi=static_cast<int8_t>(rssi);if(slot->contact.hits<65535)++slot->contact.hits;}
    }
    portEXIT_CRITICAL(&mux);
    return slot!=nullptr;
}

static bool parseTagId(const uint8_t *p,int size,uint32_t &id){
    for(int i=0;i+1<size;){
        const int len=p[i];
        if(!len||i+1+len>size)break;
        if(len==8&&p[i+1]==0xff&&p[i+2]==0xff&&p[i+3]==0xff&&p[i+4]=='B'){
            if(p[i+5]=='S'){id=0xFFFFFFFFU;return true;}
            if(p[i+5]=='T'){
                id=p[i+6]|(uint32_t(p[i+7])<<8)|(uint32_t(p[i+8])<<16);
                return true;
            }
        }
        i+=len+1;
    }
    return false;
}

static WireRecord makeWire(const DailyReport &report,uint32_t origin){
    WireRecord wire{};
    wire.magic=WIRE_MAGIC;
    wire.originId=origin&0xFFFFFFU;
    wire.report=report;
    wire.crc=esp_crc32_le(0,reinterpret_cast<const uint8_t*>(&wire),offsetof(WireRecord,crc));
    return wire;
}

static bool validWire(const WireRecord &wire){
    if(wire.magic!=WIRE_MAGIC||wire.originId>0xFFFFFFU||wire.report.version!=1
        ||wire.report.contacts.count>cfg::MAX_CONTACTS)return false;
    return wire.crc==esp_crc32_le(0,reinterpret_cast<const uint8_t*>(&wire),offsetof(WireRecord,crc));
}

static bool selectServerReport(){
    bool found=false;
    uint64_t oldest=UINT64_MAX;
    DailyReport candidate{};
    unsigned chosen=0;
    for(unsigned slot=0;slot<cfg::DAILY_QUEUE;++slot){
        DailyReport r{};
        if(dailyGet(slot,r)&&r.id<oldest){oldest=r.id;candidate=r;chosen=slot;found=true;}
    }
    if(!found){serverWireReady=false;return false;}
    serverWire=makeWire(candidate,myId);
    serverSlot=static_cast<uint16_t>(chosen);
    serverKind=1;
    serverWireReady=true;
    return true;
}

static int appendMeta(struct os_mbuf *om){
    MetaInfo meta{};
    if(serverWireReady||selectServerReport()){
        meta.available=1;
        meta.kind=serverKind;
        meta.slot=serverSlot;
        meta.size=sizeof(WireRecord);
        meta.originId=serverWire.originId;
        meta.crc=serverWire.crc;
    }
    return os_mbuf_append(om,&meta,sizeof(meta))==0?0:BLE_ATT_ERR_INSUFFICIENT_RES;
}

static int handleUpload(struct os_mbuf *om){
    const uint16_t packetLen=OS_MBUF_PKTLEN(om);
    uint8_t packet[sizeof(UploadHeader)+UPLOAD_CHUNK]{};
    if(packetLen<sizeof(UploadHeader)||packetLen>sizeof(packet)
        ||os_mbuf_copydata(om,0,packetLen,packet)!=0)return BLE_ATT_ERR_INVALID_ATTR_VALUE_LEN;
    UploadHeader h{};
    memcpy(&h,packet,sizeof(h));
    const uint16_t chunkLen=packetLen-sizeof(h);
    if(h.magic!=UPLOAD_MAGIC||h.total!=sizeof(WireRecord)||!chunkLen
        ||h.offset>h.total||chunkLen>h.total-h.offset)return BLE_ATT_ERR_INVALID_ATTR_VALUE_LEN;
    if(h.offset==0){uploadExpected=h.total;uploadReceived=0;}
    if(uploadExpected!=h.total||h.offset!=uploadReceived)return BLE_ATT_ERR_UNLIKELY;
    memcpy(uploadBuffer+h.offset,packet+sizeof(h),chunkLen);
    uploadReceived+=chunkLen;
    if(uploadReceived==uploadExpected){
        WireRecord incoming{};
        memcpy(&incoming,uploadBuffer,sizeof(incoming));
        if(!validWire(incoming))return BLE_ATT_ERR_UNLIKELY;
        RelayedReport received{incoming.originId,incoming.report};
        if(!relaySave(received))return BLE_ATT_ERR_INSUFFICIENT_RES;
        uploadExpected=uploadReceived=0;
    }
    return 0;
}

static int gattAccess(uint16_t conn,uint16_t attr,struct ble_gatt_access_ctxt *ctxt,void *){
    (void)conn;(void)attr;
    const uint16_t uuid=ble_uuid_u16(ctxt->chr->uuid);
    if(ctxt->op==BLE_GATT_ACCESS_OP_READ_CHR){
        if(uuid==META_UUID)return appendMeta(ctxt->om);
        if(uuid==DATA_UUID){
            if(!serverWireReady&&!selectServerReport())return BLE_ATT_ERR_UNLIKELY;
            return os_mbuf_append(ctxt->om,&serverWire,sizeof(serverWire))==0?0:BLE_ATT_ERR_INSUFFICIENT_RES;
        }
    }
    if(ctxt->op==BLE_GATT_ACCESS_OP_WRITE_CHR){
        if(uuid==ACK_UUID){
            AckInfo ack{};
            if(OS_MBUF_PKTLEN(ctxt->om)!=sizeof(ack)||os_mbuf_copydata(ctxt->om,0,sizeof(ack),&ack)!=0
                ||!serverWireReady||ack.kind!=serverKind||ack.slot!=serverSlot)return BLE_ATT_ERR_UNLIKELY;
            DailyReport active{};
            if(!dailyGet(serverSlot,active)||active.id!=serverWire.report.id||!dailyRemove(serverSlot))return BLE_ATT_ERR_UNLIKELY;
            serverWireReady=false;
            return 0;
        }
        if(uuid==UPLOAD_UUID)return handleUpload(ctxt->om);
    }
    return BLE_ATT_ERR_UNLIKELY;
}

static struct ble_gatt_chr_def gattCharacteristics[]={
    {.uuid=&metaUuid.u,.access_cb=gattAccess,.arg=nullptr,.descriptors=nullptr,.flags=BLE_GATT_CHR_F_READ,.min_key_size=0,.val_handle=&metaHandle,.cpfd=nullptr},
    {.uuid=&dataUuid.u,.access_cb=gattAccess,.arg=nullptr,.descriptors=nullptr,.flags=BLE_GATT_CHR_F_READ,.min_key_size=0,.val_handle=&dataHandle,.cpfd=nullptr},
    {.uuid=&ackUuid.u,.access_cb=gattAccess,.arg=nullptr,.descriptors=nullptr,.flags=BLE_GATT_CHR_F_WRITE,.min_key_size=0,.val_handle=&ackHandle,.cpfd=nullptr},
    {.uuid=&uploadUuid.u,.access_cb=gattAccess,.arg=nullptr,.descriptors=nullptr,.flags=BLE_GATT_CHR_F_WRITE,.min_key_size=0,.val_handle=&uploadHandle,.cpfd=nullptr},
    {}
};
static const struct ble_gatt_svc_def gattServices[]={
    {.type=BLE_GATT_SVC_TYPE_PRIMARY,.uuid=&serviceUuid.u,.includes=nullptr,.characteristics=gattCharacteristics},
    {}
};

static int clientServiceDiscovery(uint16_t conn,const struct ble_gatt_error *error,const struct ble_gatt_svc *svc,void *){
    if(error->status==0&&svc){
        if(ble_uuid_cmp(&svc->uuid.u,&serviceUuid.u)==0){clientServiceStart=svc->start_handle;clientServiceEnd=svc->end_handle;}
        return 0;
    }
    if(error->status==BLE_HS_EDONE){
        if(!clientServiceStart){ble_gap_terminate(conn,BLE_ERR_REM_USER_CONN_TERM);return 0;}
        const int rc=ble_gattc_disc_all_chrs(conn,clientServiceStart,clientServiceEnd,clientCharDiscovery,nullptr);
        if(rc!=0)ble_gap_terminate(conn,BLE_ERR_REM_USER_CONN_TERM);
        return 0;
    }
    ble_gap_terminate(conn,BLE_ERR_REM_USER_CONN_TERM);
    return 0;
}

static int clientCharDiscovery(uint16_t conn,const struct ble_gatt_error *error,const struct ble_gatt_chr *chr,void *){
    if(error->status==0&&chr){
        const uint16_t uuid=ble_uuid_u16(&chr->uuid.u);
        if(uuid==META_UUID)clientMetaHandle=chr->val_handle;
        else if(uuid==DATA_UUID)clientDataHandle=chr->val_handle;
        else if(uuid==ACK_UUID)clientAckHandle=chr->val_handle;
        else if(uuid==UPLOAD_UUID)clientUploadHandle=chr->val_handle;
        return 0;
    }
    if(error->status==BLE_HS_EDONE){
        if(!clientMetaHandle||!clientDataHandle||!clientAckHandle||!clientUploadHandle){ble_gap_terminate(conn,BLE_ERR_REM_USER_CONN_TERM);return 0;}
        const int rc=ble_gattc_read(conn,clientMetaHandle,clientReadMeta,nullptr);
        if(rc!=0)ble_gap_terminate(conn,BLE_ERR_REM_USER_CONN_TERM);
        return 0;
    }
    ble_gap_terminate(conn,BLE_ERR_REM_USER_CONN_TERM);
    return 0;
}

static int clientReadMeta(uint16_t conn,const struct ble_gatt_error *error,struct ble_gatt_attr *attr,void *){
    if(error->status!=0||!attr||OS_MBUF_PKTLEN(attr->om)!=sizeof(MetaInfo)
        ||os_mbuf_copydata(attr->om,0,sizeof(remoteMeta),&remoteMeta)!=0){
        ble_gap_terminate(conn,BLE_ERR_REM_USER_CONN_TERM);return 0;
    }
    if(!remoteMeta.available){pushing=true;pushSlot=0;pushOffset=0;pushNext();return 0;}
    if(remoteMeta.available!=1||remoteMeta.kind!=1||remoteMeta.size!=sizeof(WireRecord)){
        ble_gap_terminate(conn,BLE_ERR_REM_USER_CONN_TERM);return 0;
    }
    clientWire={};
    const int rc=ble_gattc_read_long(conn,clientDataHandle,0,clientReadData,nullptr);
    if(rc!=0)ble_gap_terminate(conn,BLE_ERR_REM_USER_CONN_TERM);
    return 0;
}

static int clientReadData(uint16_t conn,const struct ble_gatt_error *error,struct ble_gatt_attr *attr,void *){
    if(error->status==0&&attr){
        const size_t offset=attr->offset;
        const size_t length=OS_MBUF_PKTLEN(attr->om);
        if(offset+length>sizeof(clientWire)
            ||os_mbuf_copydata(attr->om,0,length,reinterpret_cast<uint8_t*>(&clientWire)+offset)!=0){
            ble_gap_terminate(conn,BLE_ERR_REM_USER_CONN_TERM);
        }
        return 0; // read_long fournit chaque fragment, puis un rappel BLE_HS_EDONE.
    }
    if(error->status!=BLE_HS_EDONE||attr||!validWire(clientWire)
        ||clientWire.originId!=remoteMeta.originId||clientWire.crc!=remoteMeta.crc){
        ble_gap_terminate(conn,BLE_ERR_REM_USER_CONN_TERM);return 0;
    }
    RelayedReport received{clientWire.originId,clientWire.report};
    if(!relaySave(received)){ble_gap_terminate(conn,BLE_ERR_REM_USER_CONN_TERM);return 0;}
    const AckInfo ack{remoteMeta.kind,remoteMeta.slot};
    const int rc=ble_gattc_write_flat(conn,clientAckHandle,&ack,sizeof(ack),clientWriteDone,nullptr);
    if(rc!=0)ble_gap_terminate(conn,BLE_ERR_REM_USER_CONN_TERM);
    return 0;
}

static void pushNext(){
    while(pushSlot<cfg::DAILY_QUEUE){
        DailyReport report{};
        if(dailyGet(pushSlot,report)){clientWire=makeWire(report,myId);pushOffset=0;break;}
        ++pushSlot;
    }
    if(pushSlot>=cfg::DAILY_QUEUE){
        pushing=false;
        if(currentConn!=BLE_HS_CONN_HANDLE_NONE)ble_gap_terminate(currentConn,BLE_ERR_REM_USER_CONN_TERM);
        return;
    }
    const size_t remaining=sizeof(clientWire)-pushOffset;
    const size_t chunk=remaining<UPLOAD_CHUNK?remaining:UPLOAD_CHUNK;
    const UploadHeader h{UPLOAD_MAGIC,static_cast<uint16_t>(sizeof(clientWire)),pushOffset};
    memcpy(uploadPacket,&h,sizeof(h));
    memcpy(uploadPacket+sizeof(h),reinterpret_cast<const uint8_t*>(&clientWire)+pushOffset,chunk);
    const int rc=ble_gattc_write_flat(currentConn,clientUploadHandle,uploadPacket,sizeof(h)+chunk,clientWriteDone,nullptr);
    if(rc!=0){pushing=false;ble_gap_terminate(currentConn,BLE_ERR_REM_USER_CONN_TERM);}
}

static int clientWriteDone(uint16_t conn,const struct ble_gatt_error *error,struct ble_gatt_attr *,void *){
    if(error->status!=0){pushing=false;ble_gap_terminate(conn,BLE_ERR_REM_USER_CONN_TERM);return 0;}
    if(pushing){
        const size_t remaining=sizeof(clientWire)-pushOffset;
        const size_t chunk=remaining<UPLOAD_CHUNK?remaining:UPLOAD_CHUNK;
        pushOffset=static_cast<uint16_t>(pushOffset+chunk);
        if(pushOffset>=sizeof(clientWire)){
            dailyRemove(pushSlot);
            ++pushSlot;
        }
        pushNext();
        return 0;
    }
    const int rc=ble_gattc_read(conn,clientMetaHandle,clientReadMeta,nullptr);
    if(rc!=0)ble_gap_terminate(conn,BLE_ERR_REM_USER_CONN_TERM);
    return 0;
}

static int gap(struct ble_gap_event *e,void *){
    if(e->type==BLE_GAP_EVENT_DISC){
        uint32_t id=0;
        if(!parseTagId(e->disc.data,e->disc.length_data,id))return 0;
        if(id==0xFFFFFFFFU){stationSecond.store(uint32_t(esp_timer_get_time()/1000000)+1);return 0;}
        if(id&&id!=myId){registerContact(id,e->disc.rssi);}
        if(id>myId&&id<=0xFFFFFFU&&!clientInitiating.load()&&currentConn==BLE_HS_CONN_HANDLE_NONE){
            ble_gap_conn_params params{};
            params.scan_itvl=cfg::BLE_SCAN_INTERVAL_UNITS;
            params.scan_window=cfg::BLE_SCAN_WINDOW_UNITS;
            params.itvl_min=24;
            params.itvl_max=40;
            params.latency=0;
            params.supervision_timeout=400;
            params.min_ce_len=0;
            params.max_ce_len=0;
            clientInitiating=true;
            linkBusy=true;
            const int rc=ble_gap_connect(addressType,&e->disc.addr,5000,&params,gap,nullptr);
            if(rc!=0){clientInitiating=false;linkBusy=false;}
        }
        return 0;
    }
    if(e->type==BLE_GAP_EVENT_CONNECT){
        if(e->connect.status!=0){clientInitiating=false;linkBusy=false;return 0;}
        currentConn=e->connect.conn_handle;
        linkBusy=true;
        serverWireReady=false;
        uploadExpected=uploadReceived=0;
        clientMetaHandle=clientDataHandle=clientAckHandle=clientUploadHandle=0;
        clientServiceStart=clientServiceEnd=0;
        if(clientInitiating.exchange(false)){
            const int rc=ble_gattc_disc_svc_by_uuid(currentConn,&serviceUuid.u,clientServiceDiscovery,nullptr);
            if(rc!=0)ble_gap_terminate(currentConn,BLE_ERR_REM_USER_CONN_TERM);
        }
        return 0;
    }
    if(e->type==BLE_GAP_EVENT_DISCONNECT){
        currentConn=BLE_HS_CONN_HANDLE_NONE;
        clientInitiating=false;
        linkBusy=false;
        serverWireReady=false;
        pushing=false;
        return 0;
    }
    return 0;
}

static void onReset(int reason){synced=false;ESP_LOGE("ble","Reset NimBLE %d",reason);}
static void onSync(){if(ble_hs_util_ensure_addr(0)==0&&ble_hs_id_infer_auto(0,&addressType)==0)synced=true;}
static void host(void *){nimble_port_run();hostExited=true;nimble_port_freertos_deinit();}

static bool bleInit(uint32_t id){
    myId=id&0xFFFFFFU;
    synced=false;hostExited=false;clientInitiating=false;linkBusy=false;currentConn=BLE_HS_CONN_HANDLE_NONE;
    serverWireReady=false;uploadExpected=uploadReceived=0;pushing=false;
    if(nimble_port_init()!=ESP_OK)return false;
    nimbleInitialized=true;
    ble_svc_gap_init();
    ble_svc_gatt_init();
    ble_svc_gap_device_name_set("BoarTag");
    if(ble_gatts_count_cfg(gattServices)!=0||ble_gatts_add_svcs(gattServices)!=0){nimble_port_deinit();nimbleInitialized=false;return false;}
    gattReady=true;
    ble_hs_cfg.reset_cb=onReset;
    ble_hs_cfg.sync_cb=onSync;
    nimble_port_freertos_init(host);
    hostStarted=true;
    for(int i=0;i<150&&!synced.load();i++)vTaskDelay(pdMS_TO_TICKS(20));
    return synced.load();
}

static uint32_t randomInclusive(uint32_t low,uint32_t high){
    if(high<=low)return low;
    return low+esp_random()%(high-low+1U);
}

static bool startAdvertising(){
    if(!synced.load()||!gattReady)return false;
    const uint8_t data[]={0xff,0xff,'B','T',uint8_t(myId),uint8_t(myId>>8),uint8_t(myId>>16)};
    ble_hs_adv_fields f{};
    f.flags=BLE_HS_ADV_F_DISC_GEN|BLE_HS_ADV_F_BREDR_UNSUP;
    f.mfg_data=data;
    f.mfg_data_len=sizeof(data);
    if(ble_gap_adv_set_fields(&f)!=0)return false;
    const uint32_t intervalMs=randomInclusive(cfg::BLE_ADV_INTERVAL_MIN_MS,
                                             cfg::BLE_ADV_INTERVAL_MAX_MS);
    const uint16_t intervalUnits=static_cast<uint16_t>((intervalMs*8U+2U)/5U);
    ble_gap_adv_params a{};
    a.conn_mode=BLE_GAP_CONN_MODE_UND;
    a.disc_mode=BLE_GAP_DISC_MODE_GEN;
    a.itvl_min=intervalUnits;
    a.itvl_max=intervalUnits;
    return ble_gap_adv_start(addressType,nullptr,BLE_HS_FOREVER,&a,gap,nullptr)==0;
}

static bool startScanning(){
    if(!synced.load()||!gattReady)return false;
    ble_gap_disc_params d{};
    d.passive=1;
    d.filter_duplicates=0;
    d.itvl=cfg::BLE_SCAN_INTERVAL_UNITS;
    d.window=cfg::BLE_SCAN_WINDOW_UNITS;
    return ble_gap_disc(addressType,BLE_HS_FOREVER,&d,gap,nullptr)==0;
}

bool bleRunCycle(uint32_t id){
    const uint32_t jitter=randomInclusive(0,cfg::BLE_START_JITTER_MAX_MS);
    if(jitter)vTaskDelay(pdMS_TO_TICKS(jitter));
    if(!bleInit(id)){
        bleStop();
        return false;
    }

    // Creneau synchronise : tous les tags se reveillent au meme instant UTC.
    // Annonce et scan passif SIMULTANES pendant BLE_WINDOW_MS, sinon deux tags
    // qui annoncent puis scannent en meme temps ne se verraient jamais.
    const bool advertising=startAdvertising();
    const bool scanning=!linkBusy.load()&&startScanning();
    if(advertising&&!scanning&&!linkBusy.load()){
        // Repli si le controleur refuse le mode simultane : ordre tire au sort,
        // une moitie du creneau pour chaque role (detection ~1 fois sur 2).
        ble_gap_adv_stop();
        const bool advFirst=(esp_random()&1U)!=0;
        for(int phase=0;phase<2;++phase){
            const bool adv=(phase==0)==advFirst;
            const bool started=adv?startAdvertising():(!linkBusy.load()&&startScanning());
            if(started)vTaskDelay(pdMS_TO_TICKS(cfg::BLE_WINDOW_MS/2));
            if(ble_gap_adv_active())ble_gap_adv_stop();
            if(ble_gap_disc_active())ble_gap_disc_cancel();
        }
    }else{
        vTaskDelay(pdMS_TO_TICKS(cfg::BLE_WINDOW_MS));
    }
    if(ble_gap_adv_active())ble_gap_adv_stop();
    if(ble_gap_disc_active())ble_gap_disc_cancel();

    const int64_t deadline=esp_timer_get_time()
        +static_cast<int64_t>(cfg::BLE_TRANSFER_TIMEOUT_MS)*1000LL;
    while(linkBusy.load()&&esp_timer_get_time()<deadline){
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    bleStop();
    return true;
}

void bleStop(){
    if(!nimbleInitialized)return;
    if(synced.load()){
        ble_gap_disc_cancel();
        ble_gap_adv_stop();
        if(currentConn!=BLE_HS_CONN_HANDLE_NONE)ble_gap_terminate(currentConn,BLE_ERR_REM_USER_CONN_TERM);
    }
    if(hostStarted){
        nimble_port_stop();
        for(int i=0;i<100&&!hostExited.load();++i)vTaskDelay(pdMS_TO_TICKS(10));
        hostStarted=false;
    }
    nimble_port_deinit();
    nimbleInitialized=false;
    synced=false;gattReady=false;currentConn=BLE_HS_CONN_HANDLE_NONE;
    linkBusy=false;
}

bool stationRecentlySeen(){
    const uint32_t last=stationSecond.load(),now=uint32_t(esp_timer_get_time()/1000000)+1;
    return last&&uint32_t(now-last)<30;
}
void contactsSnapshot(uint32_t day,ContactList &out){
    out={};out.day=day;
    portENTER_CRITICAL(&mux);
    for(const auto &e:table)if(e.used&&e.day==day&&out.count<cfg::MAX_CONTACTS)out.items[out.count++]=e.contact;
    portEXIT_CRITICAL(&mux);
}
void contactsPurge(uint32_t beforeDay){
    portENTER_CRITICAL(&mux);
    for(auto &e:table)if(e.used&&e.day<beforeDay)e.used=false;
    portEXIT_CRITICAL(&mux);
}
