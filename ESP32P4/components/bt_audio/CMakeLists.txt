idf_component_register(
    SRCS "bt_a2dp_source.c" "bt_app_core.c" "melody.c" "tone.c"
    INCLUDE_DIRS "include"
    PRIV_INCLUDE_DIRS "."
    REQUIRES bt esp_hosted ui_core wifi_hosted font_storage
)