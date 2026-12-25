idf_component_register(
    SRCS
        "ui_core.c"
        "ui_theme.c"
        "ui_event.c"
        "lv_mem_psram.c"
    INCLUDE_DIRS "include"
    REQUIRES lvgl board_fl7702ni resource_manager system_service esp_timer esp_driver_ppa nvs_flash heap touch_sound haptic
)

# lv_mem_psram.c implements the LVGL memory core (CONFIG_LV_USE_CUSTOM_MALLOC).
# LVGL's archive is linked before this component, so reference one of the
# symbols explicitly to make sure the object is pulled into the link.
target_link_libraries(${COMPONENT_LIB} INTERFACE "-Wl,--undefined=lv_mem_init")
