idf_component_register(
    SRCS "sd_card.c"
    INCLUDE_DIRS "include"
    REQUIRES
        fatfs
        sdmmc
        esp_driver_sdmmc
        esp_driver_gpio
        esp_hw_support
)