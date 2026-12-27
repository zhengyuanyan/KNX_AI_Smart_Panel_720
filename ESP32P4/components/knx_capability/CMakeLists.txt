idf_component_register(
    SRCS
        "knx_tool_registry.c"
        "knx_device_tools.c"
        "knx_light_tools.c"
        "knx_climate_tools.c"
        "knx_curtain_tools.c"
        "knx_scene_tools.c"
    INCLUDE_DIRS "include"
    PRIV_INCLUDE_DIRS "."
    REQUIRES
        device_model
        device_registry
        knx_service
        cjson
        claw_lua_runtime
    PRIV_REQUIRES
        freertos
        esp_timer
        log
)
