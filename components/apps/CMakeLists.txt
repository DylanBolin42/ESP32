idf_component_register(
    SRCS "apps.cpp" "home_app.cpp" "menu_app.cpp" "control_app.cpp"
    INCLUDE_DIRS "include"
    REQUIRES app_framework services board event_bus esp_timer
)
