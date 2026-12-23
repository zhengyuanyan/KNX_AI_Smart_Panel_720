idf_component_register(
    SRCS "board_w25q128.c"
    INCLUDE_DIRS "include"
    REQUIRES
        spi_flash
        esp_driver_spi
        esp_driver_gpio
)
