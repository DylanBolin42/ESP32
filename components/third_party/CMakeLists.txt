idf_component_register(
    SRCS "lvgl_adapter.c" "pico_fido_adapter.cpp"
    INCLUDE_DIRS "include"
    REQUIRES hal_layer board
)
