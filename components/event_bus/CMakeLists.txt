idf_component_register(
    SRCS "event_bus.cpp"
    INCLUDE_DIRS "include"
    REQUIRES esp_event freertos
)
