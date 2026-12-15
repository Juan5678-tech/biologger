idf_component_register(
  SRCS "main.cpp" "hardware.cpp" "ble.cpp" "network.cpp" "persistence.cpp" "report_json.cpp"
  INCLUDE_DIRS "."
  REQUIRES bmi270_api esp_driver_i2c esp_driver_uart esp_driver_gpio esp_adc
    esp_timer esp_system nvs_flash esp_wifi esp_netif esp_event esp_http_client bt)
