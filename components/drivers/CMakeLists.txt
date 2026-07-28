idf_component_register(
    SRCS "axp2101.c" "pcf85063.c" "es8311.c" "amoled_sh8601.c"
    INCLUDE_DIRS "include"
    REQUIRES board driver esp_driver_i2c esp_driver_gpio
)
