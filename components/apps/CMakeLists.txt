idf_component_register(
    SRCS "apps.cpp" "countdown_app.cpp" "stopwatch_app.cpp" "alarm_app.cpp"
    INCLUDE_DIRS "include"
    # board：布局用的 BOARD_LCD_WIDTH / BOARD_LCD_HEIGHT（只读常量，不碰引脚）
    REQUIRES app_framework services board
)
