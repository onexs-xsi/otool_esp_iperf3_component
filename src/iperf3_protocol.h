// SPDX-License-Identifier: MIT
#pragma once

#include "otool_iperf3_types.h"
#include <stdatomic.h>

/* iperf3 协议常量 */
#define IPERF3_COOKIE_SIZE          37
#define IPERF3_CTRL_RECV_TIMEOUT_MS 10000
#define IPERF3_CONNECT_TIMEOUT_MS   5000
#define IPERF3_JSON_BUF_SIZE        2048

/* 客户端任务配置 */
#define IPERF3_CLIENT_TASK_STACK    (8 * 1024)
#define IPERF3_CLIENT_TASK_PRIO     5

/* iperf3 协议状态码（与 upstream 一致） */
#define IPERF3_TEST_START       1
#define IPERF3_TEST_RUNNING     2
#define IPERF3_TEST_END         4
#define IPERF3_PARAM_EXCHANGE   9
#define IPERF3_CREATE_STREAMS   10
#define IPERF3_SERVER_TERMINATE 11
#define IPERF3_CLIENT_TERMINATE 12
#define IPERF3_EXCHANGE_RESULTS 13
#define IPERF3_DISPLAY_RESULTS  14
#define IPERF3_IPERF_DONE       16
#define IPERF3_ACCESS_DENIED    (-1)
#define IPERF3_SERVER_ERROR     (-2)

/* UDP 握手魔数（小端字节序，无需 htonl） */
#define IPERF3_UDP_CONNECT_MSG          0x36373839u /* "6789" */
#define IPERF3_UDP_CONNECT_REPLY        0x39383736u /* "9876" */
#define IPERF3_UDP_CONNECT_REPLY_LEGACY 987654321u

int64_t iperf3_time_us(void);
void iperf3_server_run(const otool_iperf3_config_t *config, const atomic_bool *stop,
                       void (*ready)(void));
