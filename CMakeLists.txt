set(OTOOL_ESP_IPERF3_COMPONENT_SRCS
    "src/otool_iperf3_core.c"
    "src/otool_iperf3_net.c"
    "src/otool_iperf3_client.c"
)

idf_component_register(
    SRCS ${OTOOL_ESP_IPERF3_COMPONENT_SRCS}
    INCLUDE_DIRS "include"
    PRIV_INCLUDE_DIRS "src"
    REQUIRES esp_netif json freertos esp_timer esp_hw_support
)

if(COMMAND idf_component_optional_requires)
    idf_component_optional_requires(PUBLIC lwip)
endif()