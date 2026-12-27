idf_component_register(
    SRCS "app_main.c"
    INCLUDE_DIRS "."
    REQUIRES board_fl7702ni ui_core ui_nav ui_pages system_service font_storage resource_manager knx_service device_model device_registry knx_capability wifi_hosted bt_audio weather_service audio_manager mp3_player touch_sound haptic ota_service panel_log nvs_flash esp_psram claw_adapter voice_capability
)