idf_component_register(
    SRCS "services.cpp" "PowerService.c" "ui_prompt.c" "ui_font_reject_64.c" "ui_img_globe.c"
    INCLUDE_DIRS "include"
    REQUIRES hal_layer event_bus third_party lvgl esp_timer
)
