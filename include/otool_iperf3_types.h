#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef int32_t otool_iperf3_session_id_t;

typedef enum {
    OTOOL_IPERF3_MODE_TCP_CLIENT = 0,
    OTOOL_IPERF3_MODE_TCP_SERVER,
    OTOOL_IPERF3_MODE_UDP_CLIENT,
    OTOOL_IPERF3_MODE_UDP_SERVER,
} otool_iperf3_mode_t;

typedef enum {
    OTOOL_IPERF3_STATE_IDLE = 0,
    OTOOL_IPERF3_STATE_STARTING,
    OTOOL_IPERF3_STATE_RUNNING,
    OTOOL_IPERF3_STATE_STOPPING,
} otool_iperf3_state_t;

typedef struct {
    uint32_t interval_start_sec;
    uint32_t interval_end_sec;
    uint64_t interval_bytes;
    uint64_t total_bytes;
} otool_iperf3_report_t;

typedef void (*otool_iperf3_state_callback_t)(otool_iperf3_session_id_t session_id,
                                              otool_iperf3_state_t state,
                                              void *user_ctx);

typedef struct {
    otool_iperf3_mode_t mode;
    const char *server_ip;
    uint16_t port;
    uint16_t bind_port;
    uint32_t duration_sec;
    uint32_t report_interval_sec;
    uint32_t buffer_len;
    int64_t target_bitrate_bps;
    int tos;
    otool_iperf3_state_callback_t state_callback;
    void *user_ctx;
} otool_iperf3_config_t;

#ifdef __cplusplus
}
#endif