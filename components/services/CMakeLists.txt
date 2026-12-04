idf_component_register(
    SRCS "services.cpp" "PowerService.c" "ui_prompt.c" "ui_draw.c" "ui_font_reject_64.c" "ui_img_globe.c"
         "settings_service.c" "button_service.c" "ui_input.c" "imu_service.c"
         "device_service.c" "ble_service.c" "timer_service.c" "music_service.c"
    INCLUDE_DIRS "include"
    # third_party：MusicService 通过 minimp3_adapter.h 解 MP3，不直接包含第三方头文件
    REQUIRES hal_layer event_bus third_party lvgl esp_timer nvs_flash heap
)
