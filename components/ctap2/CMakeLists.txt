idf_component_register(
    SRCS "cbor_min.c" "ctap2_core.c"
    INCLUDE_DIRS "include"
    REQUIRES mbedtls esp_hw_support
)
