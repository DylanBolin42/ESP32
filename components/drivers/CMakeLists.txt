idf_component_register(
    SRCS
        "axp2101.c" "pcf85063.c" "es8311.c" "amoled_panel.c" "tca9554.c"
        "touch_panel.c" "imu_qmi8658.c" "sdcard.c"
    INCLUDE_DIRS "include"
    # fatfs / sdmmc / esp_driver_sdmmc：sdcard.c 挂载 1-bit SDMMC 上的 FAT
    # esp_driver_i2s：es8311.c 建立 I2S 通道
    # esp_timer：touch_panel.c 用单调时钟给触摸按下状态做静默超时判定
    # waveshare__* / espressif__esp_codec_dev：托管组件（依赖声明见 idf_component.yml，
    #   这里显式写出，保证"谁拉进来的"一眼可见）
    REQUIRES
        board driver esp_driver_i2c esp_driver_gpio esp_driver_spi esp_driver_i2s
        esp_timer
        esp_lcd esp_lcd_co5300 esp_lcd_touch esp_lcd_touch_ft5x06
        fatfs sdmmc esp_driver_sdmmc
        waveshare__pcf85063a waveshare__qmi8658 espressif__esp_codec_dev
)
