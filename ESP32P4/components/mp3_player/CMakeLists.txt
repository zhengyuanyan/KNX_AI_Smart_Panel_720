idf_component_register(
    SRCS "mp3_player.c"
    INCLUDE_DIRS "include"
    REQUIRES esp_audio_simple_player audio_manager sd_card ui_core
    PRIV_REQUIRES fatfs freertos heap esp_common
)
