idf_component_register(
    SRCS "panel_log.c"
    INCLUDE_DIRS "include"
    REQUIRES sd_card nvs_flash
    PRIV_REQUIRES freertos heap esp_common
)
