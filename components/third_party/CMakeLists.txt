idf_component_register(
    SRCS "lvgl_adapter.c" "minimp3_adapter.c"
    INCLUDE_DIRS "include"
    # minimp3 是单头文件第三方库：头文件只给本组件的适配器源码可见，
    # 上层通过 minimp3_adapter.h 调用，不直接包含第三方实现。
    PRIV_INCLUDE_DIRS "minimp3"
    # heap：适配器用 heap_caps_calloc 把 mp3dec_t 放到 PSRAM
    REQUIRES hal_layer board lvgl esp_timer heap
)
