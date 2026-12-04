idf_component_register(
    SRCS "hal.c" "display_hal.c" "audio_hal.c" "button_hal.c" "rtc_hal.c" "battery_hal.c" "power_hal.c" "touch_hal.c" "usb_hal.c"
         "imu_hal.c" "storage_hal.c" "ble_hal.c"
    INCLUDE_DIRS "include"
    # esp_hw_support：读芯片 MAC 作为 USB 序列号
    # espressif__esp_tinyusb：CTAPHID 需要的 USB 设备栈（依赖声明见 idf_component.yml，
    #   这里显式写出来是为了让"谁用了托管组件"一眼可见）
    # bt：NimBLE 与 BLE 控制器；只有 ble_hal.c 允许包含它的头文件
    REQUIRES board drivers esp_driver_gpio esp_hw_support espressif__esp_tinyusb bt
)
