#include "platform.h"
#include "sdkconfig.h"
#include "esp_wifi.h"
#include "esp_netif.h"
#include "esp_event.h"
#include "esp_http_client.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "cJSON.h"
#include <cstring>
#include <cstdio>
static EventGroupHandle_t events=nullptr;
static bool initialized=false;
static constexpr EventBits_t GOT_IP=1,FAILED=2;
static void event(void*,esp_event_base_t base,int32_t id,void*){
    if(base==IP_EVENT&&id==IP_EVENT_STA_GOT_IP)xEventGroupSetBits(events,GOT_IP);
    if(base==WIFI_EVENT&&id==WIFI_EVENT_STA_DISCONNECTED)xEventGroupSetBits(events,FAILED);
}
bool networkConnect(){
    if(!CONFIG_BOARTAG_SSID[0])return false;
    if(!initialized){
        ESP_ERROR_CHECK(esp_netif_init());
        esp_err_t e=esp_event_loop_create_default();
        if(e!=ESP_OK&&e!=ESP_ERR_INVALID_STATE)return false;
        if(!esp_netif_create_default_wifi_sta())return false;
        events=xEventGroupCreate();
        if(!events)return false;
        wifi_init_config_t init=WIFI_INIT_CONFIG_DEFAULT();
        ESP_ERROR_CHECK(esp_wifi_init(&init));
        ESP_ERROR_CHECK(esp_wifi_set_storage(WIFI_STORAGE_RAM));
        ESP_ERROR_CHECK(esp_event_handler_register(WIFI_EVENT,ESP_EVENT_ANY_ID,event,nullptr));
        ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT,IP_EVENT_STA_GOT_IP,event,nullptr));
        initialized=true;
    }
    wifi_config_t c{};
    snprintf((char*)c.sta.ssid,sizeof(c.sta.ssid),"%s",CONFIG_BOARTAG_SSID);
    snprintf((char*)c.sta.password,sizeof(c.sta.password),"%s",CONFIG_BOARTAG_PASSWORD);
    c.sta.threshold.authmode=WIFI_AUTH_WPA2_PSK;
    xEventGroupClearBits(events,GOT_IP|FAILED);
    if(esp_wifi_set_mode(WIFI_MODE_STA)!=ESP_OK||esp_wifi_set_config(WIFI_IF_STA,&c)!=ESP_OK||
    esp_wifi_start()!=ESP_OK){networkDisconnect();
        return false;
    }
    if(esp_wifi_connect()!=ESP_OK){networkDisconnect();
        return false;
    }
    auto bits=xEventGroupWaitBits(events,GOT_IP|FAILED,pdFALSE,pdFALSE,pdMS_TO_TICKS(8000));
    if(!(bits&GOT_IP)){networkDisconnect();
        return false;
    }return true;
}
void networkDisconnect(){if(initialized){esp_wifi_disconnect();
        esp_wifi_stop();
    }}
bool networkPost(const char *path,const char *body){
    char url[192];
    if(snprintf(url,sizeof(url),"%s%s",CONFIG_BOARTAG_SERVER,path)>=int(sizeof(url)))return false;
    esp_http_client_config_t c{};
    c.url=url;
    c.method=HTTP_METHOD_POST;
    c.timeout_ms=3000;
    c.disable_auto_redirect=true;
    auto h=esp_http_client_init(&c);
    if(!h)return false;
    esp_http_client_set_header(h,"Content-Type","application/json");
    esp_http_client_set_post_field(h,body,strlen(body));
    esp_err_t e=esp_http_client_perform(h);
    int status=esp_http_client_get_status_code(h);
    esp_http_client_cleanup(h);
    return e==ESP_OK&&status>=200&&status<300;
}
bool networkSyncTime(){
    char url[192];
    if(snprintf(url,sizeof(url),"%s/time",CONFIG_BOARTAG_SERVER)>=int(sizeof(url)))return false;
    esp_http_client_config_t c{};
    c.url=url;
    c.timeout_ms=3000;
    c.disable_auto_redirect=true;
    auto h=esp_http_client_init(&c);
    if(!h)return false;
    bool ok=false;
    char response[128]{};
    int total=0;
    if(esp_http_client_open(h,0)==ESP_OK){
        esp_http_client_fetch_headers(h);
        if(esp_http_client_get_status_code(h)==200){
            while(total<int(sizeof(response))-1){
                int n=esp_http_client_read(h,response+total,sizeof(response)-1-total);
                if(n<=0)break;
                total+=n;
            }
            auto obj=cJSON_Parse(response);
            if(obj){auto epoch=cJSON_GetObjectItemCaseSensitive(obj,"epoch");
                if(cJSON_IsNumber(epoch)&&epoch->valuedouble>=cfg::MIN_UTC&&epoch->valuedouble<cfg::MAX_UTC)
                ok=setUtc((int64_t)epoch->valuedouble);
                cJSON_Delete(obj);
            }
        }
    }
    esp_http_client_close(h);
    esp_http_client_cleanup(h);
    return ok;
}
