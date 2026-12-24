idf_component_register(
    SRCS "sd_card.c"
    INCLUDE_DIRS "include"
    REQUIRES
        fatfs
        esp_driver_spi
        esp_driver_gpio
        esp_hw_support
)
