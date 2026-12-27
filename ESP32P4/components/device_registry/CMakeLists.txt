idf_component_register(
    SRCS "device_registry.c"
    INCLUDE_DIRS "include"
    REQUIRES device_model
    PRIV_REQUIRES esp_common heap log
)
