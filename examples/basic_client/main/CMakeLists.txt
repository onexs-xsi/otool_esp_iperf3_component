idf_component_register(
    SRCS "basic_client_example.c"
    INCLUDE_DIRS "."
    REQUIRES otool_esp_iperf3_component esp_wifi nvs_flash esp_event
)
