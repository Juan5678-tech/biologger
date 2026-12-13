#include "platform.h"
#include "driver/i2c_master.h"
#include "driver/uart.h"
#include "esp_adc/adc_oneshot.h"
#include "esp_adc/adc_cali.h"
#include "esp_adc/adc_cali_scheme.h"
#include "esp_timer.h"
#include "esp_rom_sys.h"
#include "esp_sleep.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <cstdlib>
#include <ctime>
#include <sys/time.h>
extern "C" {
#include "bmi270.h"
}
static i2c_master_bus_handle_t bus=nullptr;
static i2c_master_dev_handle_t imu=nullptr,rtc=nullptr;
static bmi2_dev bosch{};
static adc_oneshot_unit_handle_t adc=nullptr;
static adc_cali_handle_t cal=nullptr;
static bool calibrated=false,imuReady=false;
static void waitMs(unsigned ms){vTaskDelay(pdMS_TO_TICKS(ms)?pdMS_TO_TICKS(ms):1);
}
static bool rd(i2c_master_dev_handle_t d,uint8_t r,uint8_t *b,size_t n){
    return d && i2c_master_transmit_receive(d,&r,1,b,n,100)==ESP_OK;
}
static bool wr(i2c_master_dev_handle_t d,uint8_t r,const uint8_t *b,size_t n){
    uint8_t buf[33];
    if(!d||n>32)return false;
    buf[0]=r;
    memcpy(buf+1,b,n);
    return i2c_master_transmit(d,buf,n+1,100)==ESP_OK;
}
static bool wr1(i2c_master_dev_handle_t d,uint8_t r,uint8_t v){return wr(d,r,&v,1);
}
static bool attach(uint8_t address,i2c_master_dev_handle_t &d){
    if(d)return true;
    if(i2c_master_probe(bus,address,50)!=ESP_OK)return false;
    i2c_device_config_t c{};
    c.dev_addr_length=I2C_ADDR_BIT_LEN_7;
    c.device_address=address;
    c.scl_speed_hz=400000;
    return i2c_master_bus_add_device(bus,&c,&d)==ESP_OK;
}
void hardwareInit(){
    gpio_deep_sleep_hold_dis();
    // Fixer le niveau AVANT de relacher le maintien : GPS_BACKUP ne doit pas
    // passer a 0, meme brievement, sinon le L70 peut perdre ses ephemerides
    // (demarrage a froid plus long, donc plus couteux). A verifier a l'oscilloscope.
    for(gpio_num_t pin:{cfg::SENSOR_POWER,cfg::MEMORY_POWER,cfg::GPS_ENABLE,
        cfg::GPS_BACKUP,cfg::LED_RED,cfg::LED_GREEN}){
        gpio_set_level(pin,pin==cfg::GPS_BACKUP?1:0);
        gpio_set_direction(pin,GPIO_MODE_OUTPUT);
        gpio_hold_dis(pin);
    }
    i2c_master_bus_config_t c{};
    c.i2c_port=I2C_NUM_0;
    c.sda_io_num=cfg::SDA;
    c.scl_io_num=cfg::SCL;
    c.clk_source=I2C_CLK_SRC_DEFAULT;
    c.glitch_ignore_cnt=7;
    c.flags.enable_internal_pullup=true;
    ESP_ERROR_CHECK(i2c_new_master_bus(&c,&bus));
    attach(0x32,rtc);
    uart_config_t u{};
    u.baud_rate=9600;
    u.data_bits=UART_DATA_8_BITS;
    u.parity=UART_PARITY_DISABLE;
    u.stop_bits=UART_STOP_BITS_1;
    u.flow_ctrl=UART_HW_FLOWCTRL_DISABLE;
    ESP_ERROR_CHECK(uart_param_config(UART_NUM_1,&u));
    ESP_ERROR_CHECK(uart_set_pin(UART_NUM_1,cfg::GPS_TX,cfg::GPS_RX,UART_PIN_NO_CHANGE,UART_PIN_NO_CHANGE));
    ESP_ERROR_CHECK(uart_driver_install(UART_NUM_1,2048,0,0,nullptr,0));
    adc_oneshot_unit_init_cfg_t a{};
    a.unit_id=ADC_UNIT_1;
    ESP_ERROR_CHECK(adc_oneshot_new_unit(&a,&adc));
    adc_oneshot_chan_cfg_t ch{};
    ch.atten=ADC_ATTEN_DB_12;
    ch.bitwidth=ADC_BITWIDTH_DEFAULT;
    ESP_ERROR_CHECK(adc_oneshot_config_channel(adc,ADC_CHANNEL_7,&ch));
#if ADC_CALI_SCHEME_LINE_FITTING_SUPPORTED
    adc_cali_line_fitting_config_t cc{};
    cc.unit_id=ADC_UNIT_1;
    cc.atten=ADC_ATTEN_DB_12;
    cc.bitwidth=ADC_BITWIDTH_DEFAULT;
    cc.default_vref=0;
    calibrated=adc_cali_create_scheme_line_fitting(&cc,&cal)==ESP_OK;
#endif
}
BatteryReading readBattery(){
    // Pont physique 4,7 M / 10 M, GPIO35; aucun pourcentage de charge déduit.
    BatteryReading b{NAN,false,calibrated,false};
    int m[16];
    for(int i=0;i<16;i++){
        int raw=0;
        if(adc_oneshot_read(adc,ADC_CHANNEL_7,&raw)!=ESP_OK)return b;
        if(!calibrated)return b;
        // Pas de Vref inventée pour commander les coupures.
        if(adc_cali_raw_to_voltage(cal,raw,&m[i])!=ESP_OK)return b;
        waitMs(2);
    }
    std::sort(m,m+16);
    float mv=(m[7]+m[8])*0.5f;
    b.volts=mv*0.001f*cfg::BATTERY_DIVIDER*cfg::BATTERY_CAL_FACTOR;
    b.highRange=mv>2450;
    // Hors plage de meilleure précision ESP32 : ne pas annoncer de SOC.
    b.valid=std::isfinite(b.volts)&&b.volts>2.0f&&b.volts<4.7f;
    return b;
}
static BMI2_INTF_RETURN_TYPE bread(uint8_t r,uint8_t *d,uint32_t n,void*){
    return rd(imu,r,d,n)?BMI2_INTF_RET_SUCCESS:(BMI2_INTF_RETURN_TYPE)-1;
}
static BMI2_INTF_RETURN_TYPE bwrite(uint8_t r,const uint8_t *d,uint32_t n,void*){
    return wr(imu,r,d,n)?BMI2_INTF_RET_SUCCESS:(BMI2_INTF_RETURN_TYPE)-1;
}
static void bdelay(uint32_t us,void*){
    if(us<10000)esp_rom_delay_us(us);
    else waitMs((us+999)/1000);
}
bool imuInit(){
    if(imuReady)return true;
    if(!attach(0x69,imu)&&!attach(0x68,imu))return false;
    memset(&bosch,0,sizeof(bosch));
    bosch.intf=BMI2_I2C_INTF;
    bosch.read=bread;
    bosch.write=bwrite;
    bosch.delay_us=bdelay;
    bosch.read_write_len=32;
    if(bmi270_init(&bosch)!=BMI2_OK)return false;
    bmi2_sens_config c{};
    c.type=BMI2_ACCEL;
    if(bmi270_get_sensor_config(&c,1,&bosch)!=BMI2_OK)return false;
    c.cfg.acc.odr=BMI2_ACC_ODR_12_5HZ;
    c.cfg.acc.range=BMI2_ACC_RANGE_4G;
    c.cfg.acc.bwp=BMI2_ACC_NORMAL_AVG4;
    c.cfg.acc.filter_perf=BMI2_POWER_OPT_MODE;
    if(bmi270_set_sensor_config(&c,1,&bosch)!=BMI2_OK){
        c.cfg.acc.filter_perf=BMI2_PERF_OPT_MODE;
        if(bmi270_set_sensor_config(&c,1,&bosch)!=BMI2_OK)return false;
    }
    if(bmi2_set_adv_power_save(BMI2_DISABLE,&bosch)!=BMI2_OK)return false;
    if(bmi2_set_fifo_config(BMI2_FIFO_ALL_EN,BMI2_DISABLE,&bosch)!=BMI2_OK)return false;
    if(bmi2_set_fifo_config(BMI2_FIFO_ACC_EN,BMI2_ENABLE,&bosch)!=BMI2_OK)return false;
    if(bmi2_set_fifo_config(BMI2_FIFO_HEADER_EN,BMI2_DISABLE,&bosch)!=BMI2_OK)return false;
    uint8_t sensor=BMI2_ACCEL;
    if(bmi270_sensor_disable(&sensor,1,&bosch)!=BMI2_OK)return false;
    imuReady=bmi2_set_adv_power_save(BMI2_ENABLE,&bosch)==BMI2_OK;
    return imuReady;
}
static void stopImu(){
    uint8_t p=0;
    if(rd(imu,BMI2_PWR_CTRL_ADDR,&p,1))wr1(imu,BMI2_PWR_CTRL_ADDR,p&~0x04);
    wr1(imu,BMI2_PWR_CONF_ADDR,0x03);
}
bool readBurst(float &meanVedba){
    meanVedba=NAN;
    gpio_set_level(cfg::SENSOR_POWER,1);
    waitMs(20);
    if(!imuInit()){
        gpio_set_level(cfg::SENSOR_POWER,0);
        return false;
    }
    bool ok=wr1(imu,BMI2_PWR_CONF_ADDR,0x02);
    esp_rom_delay_us(500);
    uint8_t p=0;
    ok=ok&&wr1(imu,BMI2_CMD_REG_ADDR,BMI2_FIFO_FLUSH_CMD)&&rd(imu,BMI2_PWR_CTRL_ADDR,&p,1);
    ok=ok&&wr1(imu,BMI2_PWR_CTRL_ADDR,p|0x04);
    if(!ok){stopImu();
        imuReady=false;
        gpio_set_level(cfg::SENSOR_POWER,0);
        return false;
    }
    // FIFO autonome : le CPU dort en light sleep pendant le remplissage
    // (auparavant : attente active ~10,5 s, CPU eveille). BLE et Wi-Fi sont
    // arretes a ce stade du cycle.
    lightSleepMs(cfg::BURST_WAIT_MS);
    uint8_t length[2]{},raw[cfg::SAMPLE_COUNT*6];
    ok=rd(imu,BMI2_FIFO_LENGTH_0_ADDR,length,2);
    int bytes=((length[1]&0x3f)<<8)|length[0];
    ok=ok&&bytes>=int(sizeof(raw))&&rd(imu,BMI2_FIFO_DATA_ADDR,raw,sizeof(raw));
    stopImu();
    gpio_set_level(cfg::SENSOR_POWER,0);
    if(!ok){imuReady=false;
        return false;
    }
    Sample samples[cfg::SAMPLE_COUNT];
    for(int i=0;i<cfg::SAMPLE_COUNT;i++){
        int16_t v[3];
        for(int k=0;k<3;k++)v[k]=(int16_t)(raw[i*6+k*2]|(uint16_t(raw[i*6+k*2+1])<<8));
        // Trames vides ou saturation : rafale entière rejetée.
        for(int k=0;k<3;k++)if(v[k]==INT16_MIN||v[k]==INT16_MAX)return false;
        samples[i]={v[0]/8192.f,v[1]/8192.f,v[2]/8192.f};
    }
    double sx=0,sy=0,sz=0,total=0;
    int count=0;
    for(int i=0;i<cfg::SAMPLE_COUNT;i++){
        sx+=samples[i].x;
        sy+=samples[i].y;
        sz+=samples[i].z;
        if(i>=cfg::STATIC_WINDOW){sx-=samples[i-cfg::STATIC_WINDOW].x;
            sy-=samples[i-cfg::STATIC_WINDOW].y;
            sz-=samples[i-cfg::STATIC_WINDOW].z;
        }
        if(i<cfg::STATIC_WINDOW-1)continue;
        double dx=samples[i].x-sx/cfg::STATIC_WINDOW;
        double dy=samples[i].y-sy/cfg::STATIC_WINDOW;
        double dz=samples[i].z-sz/cfg::STATIC_WINDOW;
        total+=sqrt(dx*dx+dy*dy+dz*dz);
        ++count;
    }
    meanVedba=float(total/count);
    return std::isfinite(meanVedba);
}
static uint8_t bcd(int x){return uint8_t((x/10)*16+x%10);
}
static int dec(uint8_t x){return (x>>4)*10+(x&15);
}
static bool goodBcd(uint8_t x){return (x&15)<10&&(x>>4)<10;
}
int64_t utcNow(){time_t t=time(nullptr);
    return t>=cfg::MIN_UTC&&t<cfg::MAX_UTC?t:0;
}
int64_t utcNowMs(){
    timeval tv{};
    if(gettimeofday(&tv,nullptr)!=0)return 0;
    if(tv.tv_sec<cfg::MIN_UTC||tv.tv_sec>=cfg::MAX_UTC)return 0;
    return int64_t(tv.tv_sec)*1000LL+tv.tv_usec/1000;
}
void lightSleepMs(uint32_t ms){
    if(!ms)return;
    // Maintenir les rails (capteur, memoire, GPS) a leur niveau pendant le sommeil.
    const gpio_num_t held[]={cfg::SENSOR_POWER,cfg::MEMORY_POWER,cfg::GPS_ENABLE,cfg::GPS_BACKUP};
    for(gpio_num_t p:held)gpio_hold_en(p);
    esp_sleep_enable_timer_wakeup(uint64_t(ms)*1000ULL);
    const esp_err_t e=esp_light_sleep_start();
    esp_sleep_disable_wakeup_source(ESP_SLEEP_WAKEUP_TIMER);
    for(gpio_num_t p:held)gpio_hold_dis(p);
    // Repli : si le light sleep est refuse, attendre normalement (CPU eveille).
    if(e!=ESP_OK)waitMs(ms);
}
bool rtcLoad(){
    uint8_t flags=0,control=0,r[8]{};
    if(!rd(rtc,0x1e,&flags,1)||(flags&0x02)||
    !rd(rtc,0x1f,&control,1)||(control&1)||!rd(rtc,0x10,r,8))return false;
    for(int i:{1,2,3,5,6,7})if(!goodBcd(r[i]))return false;
    tm t{};
    t.tm_sec=dec(r[1]&0x7f);
    t.tm_min=dec(r[2]&0x7f);
    t.tm_hour=dec(r[3]&0x3f);
    t.tm_mday=dec(r[5]&0x3f);
    t.tm_mon=dec(r[6]&0x1f)-1;
    t.tm_year=100+dec(r[7]);
    if(t.tm_sec>59||t.tm_min>59||t.tm_hour>23||t.tm_mday<1||t.tm_mday>31||t.tm_mon<0||t.tm_mon>11)return false;
    time_t e=mktime(&t);
    if(e<cfg::MIN_UTC||e>=cfg::MAX_UTC)return false;
    // Registre 0x10 du RV-8803 : centiemes de seconde. Utile pour aligner les
    // creneaux BLE entre tags a mieux que la seconde.
    const long centi=goodBcd(r[0])?dec(r[0]):0;
    timeval tv{e,centi<100?centi*10000L:0L};
    return settimeofday(&tv,nullptr)==0;
}
bool setUtc(int64_t utc){
    if(utc<cfg::MIN_UTC||utc>=cfg::MAX_UTC)return false;
    timeval tv{(time_t)utc,0};
    if(settimeofday(&tv,nullptr)!=0)return false;
    if(!rtc)return true;
    tm t{};
    time_t e=utc;
    gmtime_r(&e,&t);
    uint8_t c=0;
    if(!rd(rtc,0x1f,&c,1))return true;
    if(!wr1(rtc,0x1f,c|1))return true;
    // 0x10 est en lecture seule : écrire uniquement 0x11..0x17.
    uint8_t r[7]={bcd(t.tm_sec),bcd(t.tm_min),bcd(t.tm_hour),uint8_t(1u<<t.tm_wday),
        bcd(t.tm_mday),bcd(t.tm_mon+1),bcd((t.tm_year+1900)%100)};
    bool ok=wr(rtc,0x11,r,7);
    wr1(rtc,0x1f,c&~1);
    uint8_t f=0;
    if(ok&&rd(rtc,0x1e,&f,1))wr1(rtc,0x1e,f&~0x03);
    return true;
    // Horloge système réglée même si la RTC externe échoue.
}
static bool parseRmc(char *line,Fix &f){
    if(strlen(line)<12||line[0]!='$'||strncmp(line+3,"RMC",3))return false;
    char *star=strchr(line,'*');
    if(!star||strlen(star)<3)return false;
    uint8_t sum=0;
    for(char *p=line+1;p<star;p++)sum^=(uint8_t)*p;
    char hex[3]={star[1],star[2],0};
    char *end=nullptr;
    long expected=strtol(hex,&end,16);
    if(end!=hex+2||expected!=sum)return false;
    *star=0;
    char *fields[16];
    int n=1;
    fields[0]=line;
    for(char *p=line;*p;p++)if(*p==','){*p=0;
        if(n<16)fields[n++]=p+1;
    }
    if(n<10||strcmp(fields[2],"A")||strlen(fields[1])<6||strlen(fields[9])!=6)return false;
    for(int i=0;i<6;i++)if(fields[1][i]<'0'||fields[1][i]>'9'||fields[9][i]<'0'||fields[9][i]>'9')return false;
    auto two=[](const char *s){return (s[0]-'0')*10+s[1]-'0';
    };
    tm t{};
    t.tm_hour=two(fields[1]);
    t.tm_min=two(fields[1]+2);
    t.tm_sec=two(fields[1]+4);
    t.tm_mday=two(fields[9]);
    t.tm_mon=two(fields[9]+2)-1;
    t.tm_year=100+two(fields[9]+4);
    if(t.tm_hour>23||t.tm_min>59||t.tm_sec>59||t.tm_mday<1||t.tm_mday>31||t.tm_mon<0||t.tm_mon>11)return false;
    time_t utc=mktime(&t);
    if(utc<cfg::MIN_UTC||utc>=cfg::MAX_UTC)return false;
    auto coord=[](const char *s,const char *h,bool lat,double &v){
        char *end=nullptr;
        double x=strtod(s,&end);
        if(end==s||*end||!std::isfinite(x)||x<0)return false;
        int deg=int(x/100);
        double mins=x-deg*100;
        if(mins>=60||deg>(lat?90:180))return false;
        if(strlen(h)!=1||(lat?(h[0]!='N'&&h[0]!='S'):(h[0]!='E'&&h[0]!='W')))return false;
        v=deg+mins/60;
        if(h[0]=='S'||h[0]=='W')v=-v;
        return fabs(v)<=(lat?90:180);
    };
    if(!coord(fields[3],fields[4],true,f.lat)||!coord(fields[5],fields[6],false,f.lon))return false;
    f.utc=utc;
    f.valid=true;
    return true;
}
Fix acquireGps(){
    Fix fix{};
    gpio_set_level(cfg::GPS_ENABLE,1);
    waitMs(300);
    const int64_t deadline=esp_timer_get_time()+int64_t(cfg::GPS_TIMEOUT_MS)*1000;
    // Détecter le débit sous la MÊME échéance que le fix, jamais une attente illimitée.
    const int rates[]={9600,115200,4800,19200,38400,57600,14400};
    char line[128];
    size_t pos=0;
    int confirmations=0;
    for(int baud:rates){
        uart_set_baudrate(UART_NUM_1,baud);
        uart_flush_input(UART_NUM_1);
        int64_t probeEnd=esp_timer_get_time()+1500000;
        bool detected=false;
        while(esp_timer_get_time()<deadline){
            uint8_t ch=0;
            if(uart_read_bytes(UART_NUM_1,&ch,1,pdMS_TO_TICKS(100))==1){
                if(ch=='$')pos=0;
                if(pos>=sizeof(line)-1)pos=0;
                line[pos++]=char(ch);
                if(ch=='\n'){
                    line[pos]=0;
                    pos=0;
                    if(line[0]=='$'&&strchr(line,'*'))detected=true;
                    Fix candidate{};
                    if(parseRmc(line,candidate)){
                        fix=candidate;
                        if(++confirmations>=2){gpio_set_level(cfg::GPS_ENABLE,0);
                            return fix;
                        }
                    }
                }
            }
            if(!detected&&esp_timer_get_time()>=probeEnd)break;
        }
        if(esp_timer_get_time()>=deadline)break;
    }
    gpio_set_level(cfg::GPS_ENABLE,0);
    return fix;
}
[[noreturn]] void deepSleepFor(uint64_t sleepUs){
    bleStop();
    networkDisconnect();
    gpio_set_level(cfg::GPS_ENABLE,0);
    gpio_set_level(cfg::SENSOR_POWER,0);
    gpio_set_level(cfg::MEMORY_POWER,0);
    for(gpio_num_t p:{cfg::GPS_ENABLE,cfg::SENSOR_POWER,cfg::MEMORY_POWER,cfg::GPS_BACKUP})gpio_hold_en(p);
    gpio_deep_sleep_hold_en();
    esp_sleep_enable_timer_wakeup(sleepUs);
    esp_deep_sleep_start();
    while(true){}
}
void emergencySleep(){
    deepSleepFor(3600ULL*1000000ULL);
}
