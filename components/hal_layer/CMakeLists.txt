idf_component_register(
    SRCS "hal.c" "display_hal.c" "audio_hal.c" "button_hal.c" "rtc_hal.c" "battery_hal.c"
    INCLUDE_DIRS "include"
    REQUIRES board drivers esp_driver_gpio
)
