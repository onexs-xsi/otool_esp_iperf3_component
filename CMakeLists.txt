set(OTOOL_ESP_IPERF3_COMPONENT_SRCS
    "src/otool_iperf3_core.c"
    "src/otool_iperf3_net.c"
    "src/otool_iperf3_client.c"
    "src/otool_iperf3_server.c"
)

set(json_dep "")
if(IDF_VERSION_MAJOR LESS 6)
    set(json_dep json)
endif()
idf_component_register(
    SRCS ${OTOOL_ESP_IPERF3_COMPONENT_SRCS}
    INCLUDE_DIRS "include"
    PRIV_INCLUDE_DIRS "src"
    PRIV_REQUIRES esp_netif ${json_dep} freertos esp_timer esp_hw_support lwip
)
