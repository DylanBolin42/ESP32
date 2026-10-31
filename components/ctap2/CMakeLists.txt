idf_component_register(
    SRCS "cbor_min.c" "ctap2_core.c" "ctap2_crypto.c" "ctap2_credential.c"
         "ctap2_text.c" "ctaphid.c" "ctap2_logbuf.c" "ctap2_logflash.c"
    INCLUDE_DIRS "include"
    # priv_include 里的头（密码学封装、凭据 ID 封装）不对其它组件开放：
    # 它们是本组件的实现细节，直接调用会绕过 ctap2_process() 的参数校验。
    PRIV_INCLUDE_DIRS "priv_include"
    # esp_partition：日志镜像分区（bring-up 期把日志写进 flash，见 ctap2_logflash.h）
    REQUIRES mbedtls esp_hw_support esp_partition
)
