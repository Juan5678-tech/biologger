#pragma once

#include "driver/gpio.h"
#include "esp_err.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

// LED integrees du WildFi REV7.
namespace leds {

constexpr gpio_num_t RED_PIN = GPIO_NUM_23;
constexpr gpio_num_t GREEN_PIN = GPIO_NUM_2;

inline void red(bool on)
{
    ESP_ERROR_CHECK(
        gpio_set_level(RED_PIN, on ? 1 : 0)
    );
}

inline void green(bool on)
{
    ESP_ERROR_CHECK(
        gpio_set_level(GREEN_PIN, on ? 1 : 0)
    );
}

inline void off()
{
    red(false);
    green(false);
}

inline void init()
{
    // Preparer les niveaux bas avant d'activer les sorties.
    ESP_ERROR_CHECK(gpio_set_level(RED_PIN, 0));
    ESP_ERROR_CHECK(gpio_set_level(GREEN_PIN, 0));

    gpio_config_t config{};

    config.pin_bit_mask =
        (1ULL << static_cast<unsigned>(RED_PIN)) |
        (1ULL << static_cast<unsigned>(GREEN_PIN));

    config.mode = GPIO_MODE_OUTPUT;
    config.pull_up_en = GPIO_PULLUP_DISABLE;
    config.pull_down_en = GPIO_PULLDOWN_DISABLE;
    config.intr_type = GPIO_INTR_DISABLE;

    ESP_ERROR_CHECK(gpio_config(&config));

    off();
}

// Signal au demarrage uniquement.
// Les deux LED restent eteintes ensuite.
inline void startup()
{
    green(true);
    vTaskDelay(pdMS_TO_TICKS(200));
    green(false);

    vTaskDelay(pdMS_TO_TICKS(100));

    red(true);
    vTaskDelay(pdMS_TO_TICKS(200));
    red(false);
}

} // namespace leds