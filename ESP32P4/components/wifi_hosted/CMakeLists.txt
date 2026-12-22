idf_component_register(
    SRCS "wifi_hosted.c"
    INCLUDE_DIRS "include"
    REQUIRES esp_wifi esp_event esp_netif ui_core driver esp_hosted nvs_flash
)
