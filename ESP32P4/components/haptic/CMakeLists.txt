idf_component_register(
    SRCS "haptic.cpp"
    INCLUDE_DIRS "include"
    REQUIRES board_es8389 nvs_flash esp_driver_i2c esp_driver_gpio
    PRIV_REQUIRES espp__drv2605 freertos esp_common
)
