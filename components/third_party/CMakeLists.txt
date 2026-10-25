idf_component_register(
    SRCS "lvgl_adapter.c"
    INCLUDE_DIRS "include"
    REQUIRES hal_layer board lvgl esp_timer
)
