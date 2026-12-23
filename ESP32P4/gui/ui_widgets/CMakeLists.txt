idf_component_register(
    SRCS
        "ui_card.c"
        "ui_button.c"
        "ui_icon.c"
        "ui_switch.c"
        "ui_slider.c"
        "ui_gauge.c"
        "ui_chart.c"
        "ui_temperature.c"
        "ui_air_quality.c"
        "ui_device_card.c"
        "ui_popup.c"
        "ui_dialog.c"
        "ui_navigation.c"
        "ui_status_bar.c"
        "ui_lottie.c"
    INCLUDE_DIRS "include"
    REQUIRES lvgl ui_core
)
