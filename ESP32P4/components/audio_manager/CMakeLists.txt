idf_component_register(
    SRCS "audio_manager.c"
    INCLUDE_DIRS "include"
    REQUIRES board_es8389 bt_audio
    PRIV_REQUIRES freertos heap esp_common
)
