idf_component_register(
    SRCS "touch_sound.c"
    INCLUDE_DIRS "include"
    REQUIRES audio_manager font_storage nvs_flash
    PRIV_REQUIRES freertos heap esp_common
)
