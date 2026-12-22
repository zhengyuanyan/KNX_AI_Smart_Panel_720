idf_component_register(
    SRCS
        "fl7702ni_init_cmds.c"
        "board_fl7702ni.c"
        "board_touch_ft5x06.c"
    INCLUDE_DIRS "include"
    REQUIRES
        esp_lcd
        esp_hw_support
        esp_driver_gpio
        esp_driver_ledc
        esp_timer
)
