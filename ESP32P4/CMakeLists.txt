cmake_minimum_required(VERSION 3.16)

# The UI components (ui_core / ui_nav / ui_pages / ui_widgets) live in gui/.
set(EXTRA_COMPONENT_DIRS "${CMAKE_CURRENT_LIST_DIR}/gui")

include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(knx_smart_panel_720)

# Flash the LittleFS resource image (font .bin files) together with the app.
# Rebuild it with tools/build_littlefs.py after changing anything in resources/fs.
set(LITTLEFS_IMAGE "${CMAKE_CURRENT_LIST_DIR}/resources/littlefs.bin")
if(EXISTS "${LITTLEFS_IMAGE}")
    esptool_py_flash_to_partition(flash "littlefs" "${LITTLEFS_IMAGE}")
else()
    message(WARNING "resources/littlefs.bin not found, run: python tools/build_littlefs.py")
endif()
