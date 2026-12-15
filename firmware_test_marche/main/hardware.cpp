// Materiel du WildFi REV7 pour le firmware de test "marche".
// Les fonctions I2C, IMU, RTC et pile reprennent firmware/main/hardware.cpp
// (firmware terrain), adaptees a une acquisition continue.
#include "hardware.h"
#include "config.h"
#include "driver/i2c_master.h"
#include "driver/uart.h"
#include "esp_adc/adc_oneshot.h"
#include "esp_adc/adc_cali.h"
#include "esp_adc/adc_cali_scheme.h"
#include "esp_rom_sys.h"
#include "esp_sleep.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <ctime>
#include <sys/time.h>
extern "C" {
#include "bmi270.h"
}

static i2c_master_bus_handle_t bus = nullptr;
static i2c_master_dev_handle_t imu = nullptr, rtc = nullptr;
static bmi2_dev bosch{};
static adc_oneshot_unit_handle_t adc = nullptr;
static adc_cali_handle_t cal = nullptr;
static bool calibrated = false, imuReady = false;
static constexpr int64_t MIN_UTC_S = 1700000000LL, MAX_UTC_S = 4102444800LL;

static void waitMs(unsigned ms) { vTaskDelay(pdMS_TO_TICKS(ms) ? pdMS_TO_TICKS(ms) : 1); }

static bool rd(i2c_master_dev_handle_t d, uint8_t r, uint8_t *b, size_t n)
{
    return d && i2c_master_transmit_receive(d, &r, 1, b, n, 100) == ESP_OK;
}
static bool wr(i2c_master_dev_handle_t d, uint8_t r, const uint8_t *b, size_t n)
{
    uint8_t buf[33];
    if (!d || n > 32) return false;
    buf[0] = r;
    memcpy(buf + 1, b, n);
    return i2c_master_transmit(d, buf, n + 1, 100) == ESP_OK;
}
static bool wr1(i2c_master_dev_handle_t d, uint8_t r, uint8_t v) { return wr(d, r, &v, 1); }

static bool attach(uint8_t address, i2c_master_dev_handle_t &d)
{
    if (d) return true;
    if (i2c_master_probe(bus, address, 50) != ESP_OK) return false;
    i2c_device_config_t c{};
    c.dev_addr_length = I2C_ADDR_BIT_LEN_7;
    c.device_address = address;
    c.scl_speed_hz = 400000;
    return i2c_master_bus_add_device(bus, &c, &d) == ESP_OK;
}

void hardwareInit()
{
    gpio_deep_sleep_hold_dis();
    // GPS_BACKUP a 1 avant tout (garde les ephemerides du L70), le reste a 0.
    for (gpio_num_t pin : {cfg::SENSOR_POWER, cfg::MEMORY_POWER, cfg::GPS_ENABLE,
                           cfg::GPS_BACKUP, cfg::LED_RED, cfg::LED_GREEN}) {
        gpio_set_level(pin, pin == cfg::GPS_BACKUP ? 1 : 0);
        gpio_set_direction(pin, GPIO_MODE_OUTPUT);
        gpio_hold_dis(pin);
    }
    i2c_master_bus_config_t c{};
    c.i2c_port = I2C_NUM_0;
    c.sda_io_num = cfg::SDA;
    c.scl_io_num = cfg::SCL;
    c.clk_source = I2C_CLK_SRC_DEFAULT;
    c.glitch_ignore_cnt = 7;
    c.flags.enable_internal_pullup = true;
    ESP_ERROR_CHECK(i2c_new_master_bus(&c, &bus));
    attach(0x32, rtc);

    uart_config_t u{};
    u.baud_rate = 9600;
    u.data_bits = UART_DATA_8_BITS;
    u.parity = UART_PARITY_DISABLE;
    u.stop_bits = UART_STOP_BITS_1;
    u.flow_ctrl = UART_HW_FLOWCTRL_DISABLE;
    u.source_clk = UART_SCLK_DEFAULT;
    ESP_ERROR_CHECK(uart_param_config(UART_NUM_1, &u));
    ESP_ERROR_CHECK(uart_set_pin(UART_NUM_1, cfg::GPS_TX, cfg::GPS_RX, UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE));
    ESP_ERROR_CHECK(uart_driver_install(UART_NUM_1, 4096, 0, 0, nullptr, 0));

    adc_oneshot_unit_init_cfg_t a{};
    a.unit_id = ADC_UNIT_1;
    ESP_ERROR_CHECK(adc_oneshot_new_unit(&a, &adc));
    adc_oneshot_chan_cfg_t ch{};
    ch.atten = ADC_ATTEN_DB_12;
    ch.bitwidth = ADC_BITWIDTH_DEFAULT;
    ESP_ERROR_CHECK(adc_oneshot_config_channel(adc, ADC_CHANNEL_7, &ch));
#if ADC_CALI_SCHEME_LINE_FITTING_SUPPORTED
    adc_cali_line_fitting_config_t cc{};
    cc.unit_id = ADC_UNIT_1;
    cc.atten = ADC_ATTEN_DB_12;
    cc.bitwidth = ADC_BITWIDTH_DEFAULT;
    cc.default_vref = 0;
    calibrated = adc_cali_create_scheme_line_fitting(&cc, &cal) == ESP_OK;
#endif
}

void powerSensors(bool on)
{
    gpio_set_level(cfg::SENSOR_POWER, on ? 1 : 0);
    if (!on) imuReady = false;   // le BMI270 perd sa configuration sans alimentation
}
void powerGps(bool on) { gpio_set_level(cfg::GPS_ENABLE, on ? 1 : 0); }

float batteryVolts()
{
    // Pont 4,7 M / 10 M sur GPIO35 ; mediane de 16 lectures calibrees.
    if (!calibrated) return NAN;
    int m[16];
    for (int i = 0; i < 16; i++) {
        int raw = 0;
        if (adc_oneshot_read(adc, ADC_CHANNEL_7, &raw) != ESP_OK) return NAN;
        if (adc_cali_raw_to_voltage(cal, raw, &m[i]) != ESP_OK) return NAN;
        esp_rom_delay_us(200);
    }
    std::sort(m, m + 16);
    const float v = (m[7] + m[8]) * 0.5f * 0.001f * cfg::BATTERY_DIVIDER;
    return (std::isfinite(v) && v > 2.0f && v < 4.7f) ? v : NAN;
}

// ---------- BMI270 ----------
static BMI2_INTF_RETURN_TYPE bread(uint8_t r, uint8_t *d, uint32_t n, void *)
{
    return rd(imu, r, d, n) ? BMI2_INTF_RET_SUCCESS : (BMI2_INTF_RETURN_TYPE)-1;
}
static BMI2_INTF_RETURN_TYPE bwrite(uint8_t r, const uint8_t *d, uint32_t n, void *)
{
    return wr(imu, r, d, n) ? BMI2_INTF_RET_SUCCESS : (BMI2_INTF_RETURN_TYPE)-1;
}
static void bdelay(uint32_t us, void *)
{
    if (us < 10000) esp_rom_delay_us(us);
    else waitMs((us + 999) / 1000);
}

static bool imuInit()
{
    // Meme configuration que le firmware terrain : 12,5 Hz, +-4 g, FIFO accelero seul, sans en-tete.
    if (imuReady) return true;
    if (!attach(0x69, imu) && !attach(0x68, imu)) return false;
    memset(&bosch, 0, sizeof(bosch));
    bosch.intf = BMI2_I2C_INTF;
    bosch.read = bread;
    bosch.write = bwrite;
    bosch.delay_us = bdelay;
    bosch.read_write_len = 32;
    if (bmi270_init(&bosch) != BMI2_OK) return false;
    bmi2_sens_config c{};
    c.type = BMI2_ACCEL;
    if (bmi270_get_sensor_config(&c, 1, &bosch) != BMI2_OK) return false;
    c.cfg.acc.odr = BMI2_ACC_ODR_12_5HZ;
    c.cfg.acc.range = BMI2_ACC_RANGE_4G;
    c.cfg.acc.bwp = BMI2_ACC_NORMAL_AVG4;
    c.cfg.acc.filter_perf = BMI2_POWER_OPT_MODE;
    if (bmi270_set_sensor_config(&c, 1, &bosch) != BMI2_OK) {
        c.cfg.acc.filter_perf = BMI2_PERF_OPT_MODE;
        if (bmi270_set_sensor_config(&c, 1, &bosch) != BMI2_OK) return false;
    }
    if (bmi2_set_adv_power_save(BMI2_DISABLE, &bosch) != BMI2_OK) return false;
    if (bmi2_set_fifo_config(BMI2_FIFO_ALL_EN, BMI2_DISABLE, &bosch) != BMI2_OK) return false;
    if (bmi2_set_fifo_config(BMI2_FIFO_ACC_EN, BMI2_ENABLE, &bosch) != BMI2_OK) return false;
    if (bmi2_set_fifo_config(BMI2_FIFO_HEADER_EN, BMI2_DISABLE, &bosch) != BMI2_OK) return false;
    imuReady = true;
    return true;
}

bool imuStart()
{
    powerSensors(true);
    waitMs(20);
    if (!imuInit()) return false;
    // Comme readBurst() du terrain : PWR_CONF = 0x02 (economie avancee coupee,
    // reveil FIFO autorise), vidage de la FIFO, puis accelerometre actif.
    bool ok = wr1(imu, BMI2_PWR_CONF_ADDR, 0x02);
    esp_rom_delay_us(500);
    uint8_t p = 0;
    ok = ok && wr1(imu, BMI2_CMD_REG_ADDR, BMI2_FIFO_FLUSH_CMD) && rd(imu, BMI2_PWR_CTRL_ADDR, &p, 1);
    ok = ok && wr1(imu, BMI2_PWR_CTRL_ADDR, p | 0x04);
    if (!ok) imuReady = false;
    return ok;
}

void imuStop()
{
    uint8_t p = 0;
    if (imu && rd(imu, BMI2_PWR_CTRL_ADDR, &p, 1)) wr1(imu, BMI2_PWR_CTRL_ADDR, p & ~0x04);
    if (imu) wr1(imu, BMI2_PWR_CONF_ADDR, 0x03);
    powerSensors(false);
}

int imuReadFifo(int16_t (*out)[3], int maxSamples, bool &overflow)
{
    overflow = false;
    uint8_t length[2]{};
    if (!rd(imu, BMI2_FIFO_LENGTH_0_ADDR, length, 2)) return -1;
    const int bytes = ((length[1] & 0x3f) << 8) | length[0];
    // FIFO de 2048 octets : proche du plein = des trames ont pu etre ecrasees.
    if (bytes >= 2048 - 6) overflow = true;
    int frames = std::min(bytes / 6, maxSamples);
    if (frames <= 0) return 0;
    static uint8_t raw[6 * 64];
    frames = std::min(frames, 64);
    if (!rd(imu, BMI2_FIFO_DATA_ADDR, raw, size_t(frames) * 6)) return -1;
    int n = 0;
    for (int i = 0; i < frames; ++i) {
        int16_t v[3];
        for (int k = 0; k < 3; ++k)
            v[k] = int16_t(raw[i * 6 + k * 2] | (uint16_t(raw[i * 6 + k * 2 + 1]) << 8));
        // 0x8000 sur les 3 axes = trame vide (FIFO lue trop tot) : ignoree.
        if (v[0] == INT16_MIN && v[1] == INT16_MIN && v[2] == INT16_MIN) continue;
        out[n][0] = v[0];
        out[n][1] = v[1];
        out[n][2] = v[2];
        ++n;
    }
    if (overflow) wr1(imu, BMI2_CMD_REG_ADDR, BMI2_FIFO_FLUSH_CMD);
    return n;
}

// ---------- GPS ----------
int gpsRead(uint8_t *buf, size_t len, uint32_t timeoutMs)
{
    return uart_read_bytes(UART_NUM_1, buf, len, pdMS_TO_TICKS(timeoutMs));
}
void gpsSetBaud(int baud)
{
    uart_set_baudrate(UART_NUM_1, baud);
    uart_flush_input(UART_NUM_1);
}

// ---------- Heure ----------
static uint8_t bcd(int x) { return uint8_t((x / 10) * 16 + x % 10); }
static int dec(uint8_t x) { return (x >> 4) * 10 + (x & 15); }
static bool goodBcd(uint8_t x) { return (x & 15) < 10 && (x >> 4) < 10; }

int64_t utcNowMs()
{
    timeval tv{};
    if (gettimeofday(&tv, nullptr) != 0) return 0;
    if (tv.tv_sec < MIN_UTC_S || tv.tv_sec >= MAX_UTC_S) return 0;
    return int64_t(tv.tv_sec) * 1000LL + tv.tv_usec / 1000;
}

void setUtcMs(int64_t utcMs)
{
    timeval tv{time_t(utcMs / 1000), suseconds_t((utcMs % 1000) * 1000)};
    settimeofday(&tv, nullptr);
}

bool rtcLoad()
{
    // Identique au firmware terrain (RV-8803). Le fuseau par defaut de l'ESP32 est UTC.
    uint8_t flags = 0, control = 0, r[8]{};
    if (!rd(rtc, 0x1e, &flags, 1) || (flags & 0x02) ||
        !rd(rtc, 0x1f, &control, 1) || (control & 1) || !rd(rtc, 0x10, r, 8)) return false;
    for (int i : {1, 2, 3, 5, 6, 7}) if (!goodBcd(r[i])) return false;
    tm t{};
    t.tm_sec = dec(r[1] & 0x7f);
    t.tm_min = dec(r[2] & 0x7f);
    t.tm_hour = dec(r[3] & 0x3f);
    t.tm_mday = dec(r[5] & 0x3f);
    t.tm_mon = dec(r[6] & 0x1f) - 1;
    t.tm_year = 100 + dec(r[7]);
    if (t.tm_sec > 59 || t.tm_min > 59 || t.tm_hour > 23 || t.tm_mday < 1 || t.tm_mday > 31 ||
        t.tm_mon < 0 || t.tm_mon > 11) return false;
    const time_t e = mktime(&t);
    if (e < MIN_UTC_S || e >= MAX_UTC_S) return false;
    const long centi = goodBcd(r[0]) ? dec(r[0]) : 0;
    timeval tv{e, centi < 100 ? centi * 10000L : 0L};
    return settimeofday(&tv, nullptr) == 0;
}

void rtcStore(int64_t utcSec)
{
    if (!rtc || utcSec < MIN_UTC_S || utcSec >= MAX_UTC_S) return;
    tm t{};
    const time_t e = time_t(utcSec);
    gmtime_r(&e, &t);
    uint8_t c = 0;
    if (!rd(rtc, 0x1f, &c, 1) || !wr1(rtc, 0x1f, c | 1)) return;
    uint8_t r[7] = {bcd(t.tm_sec), bcd(t.tm_min), bcd(t.tm_hour), uint8_t(1u << t.tm_wday),
                    bcd(t.tm_mday), bcd(t.tm_mon + 1), bcd((t.tm_year + 1900) % 100)};
    const bool ok = wr(rtc, 0x11, r, 7);
    wr1(rtc, 0x1f, c & ~1);
    uint8_t f = 0;
    if (ok && rd(rtc, 0x1e, &f, 1)) wr1(rtc, 0x1e, f & ~0x03);
}

[[noreturn]] void deepSleepForever()
{
    // Aucun reveil programme : le tag dort jusqu'au prochain reset (bouton ou USB-serie).
    gpio_set_level(cfg::GPS_ENABLE, 0);
    gpio_set_level(cfg::SENSOR_POWER, 0);
    gpio_set_level(cfg::MEMORY_POWER, 0);
    gpio_set_level(cfg::LED_RED, 0);
    gpio_set_level(cfg::LED_GREEN, 0);
    for (gpio_num_t p : {cfg::GPS_ENABLE, cfg::SENSOR_POWER, cfg::MEMORY_POWER, cfg::GPS_BACKUP})
        gpio_hold_en(p);
    gpio_deep_sleep_hold_en();
    esp_deep_sleep_start();
}
