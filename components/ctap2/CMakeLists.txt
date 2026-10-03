idf_component_register(
    SRCS "cbor_min.c" "ctap2_core.c" "ctap2_crypto.c" "ctap2_credential.c"
    INCLUDE_DIRS "include"
    # priv_include 里的头（密码学封装、凭据 ID 封装）不对其它组件开放：
    # 它们是本组件的实现细节，直接调用会绕过 ctap2_process() 的参数校验。
    PRIV_INCLUDE_DIRS "priv_include"
    REQUIRES mbedtls esp_hw_support
)
