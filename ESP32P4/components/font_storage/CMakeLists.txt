idf_component_register(
    SRCS "font_storage.c"
    INCLUDE_DIRS "include"
    REQUIRES
        board_w25q128
        joltwallet__littlefs
        system_service
    PRIV_REQUIRES
        esp_timer
)
