idf_component_register(
    SRCS "touch_sound.c"
    INCLUDE_DIRS "include"
    REQUIRES board_es8389 nvs_flash
    PRIV_REQUIRES freertos esp_common
)
