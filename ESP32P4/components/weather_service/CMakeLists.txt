idf_component_register(
    SRCS "weather_service.c"
    INCLUDE_DIRS "include"
    REQUIRES
        ui_core
        device_model
        wifi_hosted
        esp_http_client
        esp_netif
        mbedtls
        esp_timer
        heap
)
