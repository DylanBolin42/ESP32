idf_component_register(
    SRCS "apps.cpp" "home_app.cpp" "menu_app.cpp" "control_app.cpp"
         "countdown_app.cpp" "stopwatch_app.cpp" "alarm_app.cpp" "music_app.cpp"
         "ring_app.cpp" "UiWidgets.cpp"
    INCLUDE_DIRS "include"
    REQUIRES app_framework services board event_bus esp_timer
)
