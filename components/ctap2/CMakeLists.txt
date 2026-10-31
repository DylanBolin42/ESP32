idf_component_register(
    SRCS "cbor_min.c" "ctap2_core.c" "ctap2_crypto.c" "ctap2_credential.c"
         "ctap2_resident.c" "ctap2_resident_codec.c" "ctap2_ga_pending.c"
         "ctap2_text.c" "ctaphid.c" "ctap2_logbuf.c" "ctap2_logflash.c"
    INCLUDE_DIRS "include"
    # priv_include 里的头（密码学封装、凭据 ID 封装、常驻凭据格式）不对其它组件开放：
    # 它们是本组件的实现细节，直接调用会绕过 ctap2_process() 的参数校验。
    PRIV_INCLUDE_DIRS "priv_include"
    # esp_partition：日志镜像分区（bring-up 期把日志写进 flash，见 ctap2_logflash.h）
    # esp_timer：getNextAssertion 的待取状态要判定超时
    REQUIRES mbedtls esp_hw_support esp_partition esp_timer
)
