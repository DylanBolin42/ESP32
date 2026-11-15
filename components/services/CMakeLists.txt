idf_component_register(
    SRCS "services.cpp" "ui_prompt.c" "ui_draw.c" "ui_font_reject_64.c" "ui_img_globe.c"
         "settings_service.c" "button_service.c" "ui_input.c" "imu_service.c"
         "device_service.c" "timer_service.c"
    INCLUDE_DIRS "include"
    REQUIRES hal_layer event_bus third_party lvgl esp_timer nvs_flash heap
)
