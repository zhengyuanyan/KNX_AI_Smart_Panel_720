idf_component_register(
    SRCS
        "device_model.c"
        "device_model_ui.c"
        "device_model_xml.c"
    INCLUDE_DIRS "include"
    REQUIRES knx_service knx_app ui_core
)
