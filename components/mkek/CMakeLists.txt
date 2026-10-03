idf_component_register(
    SRCS "mkek_policy.c"
    INCLUDE_DIRS "include"
    # priv_include 里的 mkek_policy.h 是本组件的实现细节：它暴露的是"策略 + 可注入
    # 后端"，直接调用会绕过 mkek_derive() 的设备侧后端绑定。
    PRIV_INCLUDE_DIRS "priv_include"
    # 本文件（策略层）刻意不需要任何 IDF 组件，见 mkek_policy.c 顶部说明。
    # 设备侧后端所需的 efuse / esp_hw_support 由任务 2 加进来。
)
