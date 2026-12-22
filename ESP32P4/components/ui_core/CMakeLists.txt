idf_component_register(
    SRCS
        "ui_core.c"
        "ui_theme.c"
        "ui_event.c"
    INCLUDE_DIRS "include"
    REQUIRES lvgl board_fl7702ni resource_manager system_service esp_timer esp_driver_ppa nvs_flash
)
