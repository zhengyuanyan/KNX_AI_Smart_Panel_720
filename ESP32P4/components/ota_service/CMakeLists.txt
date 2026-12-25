idf_component_register(
    SRCS "ota_service.c"
    INCLUDE_DIRS "include"
    REQUIRES esp_hosted esp_wifi app_update esp_partition esp_app_format
    PRIV_REQUIRES freertos heap esp_common
)
