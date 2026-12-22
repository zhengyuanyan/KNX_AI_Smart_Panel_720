# knx_app: the application header of the device (knxprod.h, generated from
# KNX_Smart_Panel_720.h by tools/make_knxprod.py) plus the C facade that binds
# its knx.paramByte()/paramData() accessors to knx_service.

idf_component_register(
    SRCS
        "knx_app.c"
    INCLUDE_DIRS "include"
    REQUIRES knx_service
)
