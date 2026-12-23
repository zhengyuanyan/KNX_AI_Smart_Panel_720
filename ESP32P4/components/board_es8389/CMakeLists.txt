idf_component_register(
    SRCS "board_es8389.c"
    INCLUDE_DIRS "include"
    REQUIRES
        esp_driver_i2c
        esp_driver_i2s
        esp_driver_gpio
        esp_codec_dev
)