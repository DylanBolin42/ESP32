idf_component_register(
    SRCS "main.cpp" "ctap2_serial_debug.c" "ctap2_glue.c" "ctap2_usb_glue.c"
    INCLUDE_DIRS "."
    REQUIRES board hal_layer event_bus services app_framework apps ctap2 mkek credstore nvs_flash
)
