idf_component_register(
    SRCS "mkek_policy.c" "mkek_efuse.c"
    INCLUDE_DIRS "include"
    # priv_include 里的 mkek_policy.h 是本组件的实现细节：它暴露的是"策略 + 可注入
    # 后端"，直接调用会绕过 mkek_derive() 的设备侧后端绑定。
    PRIV_INCLUDE_DIRS "priv_include"
    # efuse：读密钥块状态（purpose、读保护位）。必须显式列出——esp_hw_support
    #   只把 efuse 作为私有依赖，不会把它传递给本组件。
    # esp_hw_support：HMAC 外设（esp_hmac_calculate，upstream 模式）
    REQUIRES efuse esp_hw_support
)
