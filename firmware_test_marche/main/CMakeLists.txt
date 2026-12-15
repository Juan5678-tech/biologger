idf_component_register(
  SRCS "main.cpp" "hardware.cpp" "storage.cpp" "nmea.cpp" "record.cpp"
  INCLUDE_DIRS "."
  REQUIRES bmi270_api esp_driver_i2c esp_driver_uart esp_driver_gpio esp_adc
    esp_timer esp_system esp_partition)
