idf_component_register(
    SRCS "apps.cpp" "control_app.cpp"
    INCLUDE_DIRS "include"
    REQUIRES app_framework services board esp_timer
)
