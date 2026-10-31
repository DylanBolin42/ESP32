idf_component_register(
    SRCS "credstore_nvs.c"
    INCLUDE_DIRS "include"
    # nvs_flash：分区挂载与读写；esp_partition：整分区擦除（reset 的恢复路径）
    REQUIRES nvs_flash esp_partition
)
