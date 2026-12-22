# KNX service: OpenKNX/knx V2.4.0 (TP1, Bau07B0) + OpenKNX/tpuart 1.1.0
# vendored under third_party/ plus an ESP-IDF platform/port layer.

set(knx_dir "third_party/openknx_knx/src")
set(tpuart_dir "third_party/openknx_tpuart/src")

file(GLOB KNX_SRCS "${knx_dir}/knx/*.cpp" "${knx_dir}/knx/*.c")
file(GLOB TPUART_SRCS "${tpuart_dir}/TPUart/*.cpp")

idf_component_register(
    SRCS
        ${KNX_SRCS}
        ${TPUART_SRCS}
        "src/knx_types.c"
        "src/knx_dpt.c"
        "src/arduino_shim.cpp"
        "src/esp_idf_platform.cpp"
        "src/tpuart_espidf.cpp"
        "src/knx_service.cpp"
    INCLUDE_DIRS
        "include"
        "${knx_dir}"
        "${tpuart_dir}"
    REQUIRES
        esp_driver_uart
        esp_driver_gpio
        esp_timer
        esp_system
        efuse
)

# KNX stack configuration (see OpenKNX/knx src/knx/config.h):
#   MASK_VERSION 0x07B0 = TP1 device (Bau07B0)
#   KNX_FLASH_SIZE 0x8000 = 32 KB EEPROM emulation (ETS parameters are 14336 bytes)
target_compile_definitions(${COMPONENT_LIB} PRIVATE
    MASK_VERSION=0x07B0
    KNX_NO_AUTOMATIC_GLOBAL_INSTANCE=1
    KNX_FLASH_SIZE=0x8000
)

# Transceiver chip selection: NCN5120/NCN5121/NCN5130 (BCU_NCN5120) vs
# TP-UART-2/2+ (BCU_TPUART2). The OpenKNX knx stack picks the BCU type with
# the NCN5120 compile flag (see knx/tpuart_data_link_layer.cpp).
if(CONFIG_KNX_TPUART_CHIP_NCN5120)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE NCN5120=1)
endif()

# The vendored stack is compiled as-is; keep third party warnings non-fatal and quiet.
target_compile_options(${COMPONENT_LIB} PRIVATE -Wno-error -Wno-missing-field-initializers)
