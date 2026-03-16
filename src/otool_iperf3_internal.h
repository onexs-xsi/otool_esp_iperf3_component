/*
 * otool_iperf3_internal.h
 *
 * iperf3 客户端引擎内部头文件，定义协议常量、运行时上下文和内部接口。
 * 本文件仅供组件内部使用，不对外暴露。
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>

#include "esp_err.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"

#include "otool_iperf3.h"

#ifdef __cplusplus
extern "C" {
#endif

/* iperf3 协议常量 */
#define IPERF3_COOKIE_SIZE          37
#define IPERF3_DEFAULT_PORT         5201
#define IPERF3_CTRL_RECV_TIMEOUT_MS 10000
#define IPERF3_CONNECT_TIMEOUT_MS   5000
#define IPERF3_JSON_BUF_SIZE        2048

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
#define IPERF3_IPERF_START      15
#define IPERF3_IPERF_DONE       16
#define IPERF3_ACCESS_DENIED    (-1)
#define IPERF3_SERVER_ERROR     (-2)

/* UDP 握手魔数 */
#define IPERF3_UDP_CONNECT_MSG      0x36373839  /* "6789" */
#define IPERF3_UDP_CONNECT_REPLY    0x39383736  /* "9876" */
#define IPERF3_UDP_CONNECT_REPLY_LEGACY 987654321

/* 默认参数 */
#define IPERF3_DEFAULT_TCP_BLKSIZE  (128 * 1024)
#define IPERF3_DEFAULT_UDP_BLKSIZE  1460

/* 周期报告统计 */
typedef struct {
    uint64_t bytes_sent;
    uint64_t bytes_received;
    uint32_t packets_sent;
    uint32_t packets_lost;
    uint32_t packets_ooo;
    double jitter;
} iperf3_interval_stats_t;

/* 客户端运行时上下文 */
typedef struct {
    /* 配置（从用户传入拷贝） */
    otool_iperf3_config_t config;
    otool_iperf3_session_id_t session_id;

    /* 协议状态 */
    int8_t server_state;
    char cookie[IPERF3_COOKIE_SIZE];

    /* 套接字 */
    int ctrl_sock;
    int data_sock;

    /* 传输参数（协商后） */
    int blksize;
    uint8_t *send_buf;

    /* 运行控制 */
    volatile bool running;
    volatile bool stop_requested;
    TaskHandle_t task_handle;
    SemaphoreHandle_t done_sem;

    /* 统计 */
    uint64_t total_bytes;
    uint32_t total_packets;
    uint32_t interval_count;
    int64_t start_time_us;
    int64_t last_report_time_us;

    /* UDP 专用 */
    uint32_t udp_packet_count;
    double udp_jitter;
    uint32_t udp_lost;
    uint32_t udp_ooo;
} iperf3_client_ctx_t;

/*
 * 客户端引擎接口
 */

/* 分配并初始化客户端上下文 */
iperf3_client_ctx_t *iperf3_client_ctx_create(const otool_iperf3_config_t *config,
                                               otool_iperf3_session_id_t session_id);

/* 释放客户端上下文 */
void iperf3_client_ctx_destroy(iperf3_client_ctx_t *ctx);

/* 客户端主执行函数（在 FreeRTOS task 内运行） */
void iperf3_client_task(void *arg);

/*
 * 协议层接口
 */

/* 生成 cookie（随机 36 字节 base32 + NUL） */
void iperf3_make_cookie(char *cookie);

/* 建立控制通道并发送 cookie */
esp_err_t iperf3_ctrl_connect(iperf3_client_ctx_t *ctx);

/* 从控制通道读取 1 字节状态码 */
esp_err_t iperf3_ctrl_recv_state(iperf3_client_ctx_t *ctx, int8_t *state);

/* 向控制通道发送 1 字节状态码 */
esp_err_t iperf3_ctrl_send_state(iperf3_client_ctx_t *ctx, int8_t state);

/* 发送测试参数（JSON） */
esp_err_t iperf3_send_parameters(iperf3_client_ctx_t *ctx);

/* 接收并解析服务端返回的结果（JSON） */
esp_err_t iperf3_recv_results(iperf3_client_ctx_t *ctx);

/* 发送客户端结果（JSON） */
esp_err_t iperf3_send_results(iperf3_client_ctx_t *ctx);

/*
 * 数据通道接口
 */

/* 创建数据流连接 */
esp_err_t iperf3_stream_connect(iperf3_client_ctx_t *ctx);

/* TCP 发送主循环 */
esp_err_t iperf3_tcp_client_run(iperf3_client_ctx_t *ctx);

/* UDP 发送主循环 */
esp_err_t iperf3_udp_client_run(iperf3_client_ctx_t *ctx);

/*
 * 报告接口
 */

/* 打印 interval 报告 */
void iperf3_report_interval(iperf3_client_ctx_t *ctx,
                             double start_sec, double end_sec,
                             uint64_t bytes, double bitrate_mbps);

/* 打印 summary 报告 */
void iperf3_report_summary(iperf3_client_ctx_t *ctx);

/*
 * 工具函数
 */

/* 当前微秒时间戳 */
int64_t iperf3_time_us(void);

/* 带超时的精确读取 n 字节 */
int iperf3_nread(int fd, void *buf, size_t count, int timeout_ms);

/* 写入 n 字节（带 EINTR 重试） */
int iperf3_nwrite(int fd, const void *buf, size_t count);

/* JSON 读取（先读 4 字节长度，再读 JSON 文本） */
esp_err_t iperf3_json_read(int fd, char *buf, size_t buf_size, int timeout_ms);

/* JSON 写入（先写 4 字节长度，再写 JSON 文本） */
esp_err_t iperf3_json_write(int fd, const char *json_str);

#ifdef __cplusplus
}
#endif
