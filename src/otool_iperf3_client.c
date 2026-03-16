/*
 * SPDX-FileCopyrightText: 2024-2025 onexs-xsi
 *
 * SPDX-License-Identifier: MIT
 */

/*
 * otool_iperf3_client.c
 *
 * iperf3 客户端执行引擎。
 * 实现控制通道状态机、TCP/UDP 数据发送循环、interval/summary 报告。
 */

#include "otool_iperf3_internal.h"

#include <string.h>
#include <stdlib.h>
#include <errno.h>

#include <sys/socket.h>
#include <arpa/inet.h>
#include <unistd.h>

#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "iperf3_cli";

/* ---- 上下文管理 ---- */

iperf3_client_ctx_t *iperf3_client_ctx_create(const otool_iperf3_config_t *config,
                                               otool_iperf3_session_id_t session_id)
{
    iperf3_client_ctx_t *ctx = (iperf3_client_ctx_t *)calloc(1, sizeof(iperf3_client_ctx_t));
    if (ctx == NULL) {
        return NULL;
    }

    ctx->config = *config;
    ctx->session_id = session_id;
    ctx->ctrl_sock = -1;
    ctx->data_sock = -1;
    ctx->running = false;
    ctx->stop_requested = false;
    ctx->blksize = 0;
    ctx->send_buf = NULL;
    ctx->task_handle = NULL;

    ctx->done_sem = xSemaphoreCreateBinary();
    if (ctx->done_sem == NULL) {
        free(ctx);
        return NULL;
    }

    return ctx;
}

void iperf3_client_ctx_destroy(iperf3_client_ctx_t *ctx)
{
    if (ctx == NULL) {
        return;
    }

    if (ctx->data_sock >= 0) {
        close(ctx->data_sock);
        ctx->data_sock = -1;
    }
    if (ctx->ctrl_sock >= 0) {
        close(ctx->ctrl_sock);
        ctx->ctrl_sock = -1;
    }
    if (ctx->send_buf != NULL) {
        free(ctx->send_buf);
        ctx->send_buf = NULL;
    }
    if (ctx->done_sem != NULL) {
        vSemaphoreDelete(ctx->done_sem);
        ctx->done_sem = NULL;
    }

    free(ctx);
}

/* ---- 报告 ---- */

void iperf3_report_interval(iperf3_client_ctx_t *ctx,
                             double start_sec, double end_sec,
                             uint64_t bytes, double bitrate_mbps)
{
    (void)ctx;
    ESP_LOGI(TAG, "[%5.1f-%5.1f sec]  %llu Bytes  %.2f Mbits/sec",
             start_sec, end_sec, (unsigned long long)bytes, bitrate_mbps);
}

void iperf3_report_summary(iperf3_client_ctx_t *ctx)
{
    int64_t elapsed_us = iperf3_time_us() - ctx->start_time_us;
    double elapsed_sec = (double)elapsed_us / 1000000.0;
    double bitrate = 0;
    if (elapsed_sec > 0.001) {
        bitrate = (double)ctx->total_bytes * 8.0 / elapsed_sec / 1000000.0;
    }

    bool is_udp = (ctx->config.mode == OTOOL_IPERF3_MODE_UDP_CLIENT);

    ESP_LOGI(TAG, "- - - - - - - - - - - - - - - - - -");
    ESP_LOGI(TAG, "[ ID] Interval           Transfer     Bitrate");

    if (is_udp) {
        ESP_LOGI(TAG, "[  1] %5.1f-%5.1f sec  %llu Bytes  %.2f Mbits/sec  "
                 "%lu/%lu (%.1f%% loss)",
                 0.0, elapsed_sec,
                 (unsigned long long)ctx->total_bytes, bitrate,
                 (unsigned long)ctx->udp_lost, (unsigned long)ctx->total_packets,
                 ctx->total_packets > 0 ?
                     (double)ctx->udp_lost * 100.0 / ctx->total_packets : 0.0);
    } else {
        ESP_LOGI(TAG, "[  1] %5.1f-%5.1f sec  %llu Bytes  %.2f Mbits/sec",
                 0.0, elapsed_sec,
                 (unsigned long long)ctx->total_bytes, bitrate);
    }

    ESP_LOGI(TAG, "iperf3 Done.");
}

/* ---- TCP 客户端发送 ---- */

esp_err_t iperf3_tcp_client_run(iperf3_client_ctx_t *ctx)
{
    int blksize = ctx->blksize;
    if (blksize <= 0) {
        blksize = IPERF3_DEFAULT_TCP_BLKSIZE;
    }
    /* 限制 ESP 上的 buffer 不超过 16KB 以节省内存 */
    if (blksize > 16384) {
        blksize = 16384;
    }

    ctx->send_buf = (uint8_t *)malloc(blksize);
    if (ctx->send_buf == NULL) {
        ESP_LOGE(TAG, "Failed to allocate send buffer (%d)", blksize);
        return ESP_ERR_NO_MEM;
    }
    /* 用简单递增模式填充 payload */
    for (int i = 0; i < blksize; i++) {
        ctx->send_buf[i] = (uint8_t)(i & 0xFF);
    }

    int64_t duration_us = (int64_t)ctx->config.duration_sec * 1000000;
    int64_t report_interval_us = (int64_t)ctx->config.report_interval_sec * 1000000;

    ctx->start_time_us = iperf3_time_us();
    ctx->last_report_time_us = ctx->start_time_us;

    uint64_t interval_bytes = 0;
    uint32_t interval_idx = 0;

    ESP_LOGI(TAG, "TCP client sending, blksize=%d, duration=%lu sec",
             blksize, (unsigned long)ctx->config.duration_sec);

    while (!ctx->stop_requested) {
        int64_t now_us = iperf3_time_us();
        int64_t elapsed_us = now_us - ctx->start_time_us;

        if (elapsed_us >= duration_us) {
            break;
        }

        int r = send(ctx->data_sock, ctx->send_buf, blksize, 0);
        if (r < 0) {
            if (errno == EINTR || errno == EAGAIN) {
                vTaskDelay(1);
                continue;
            }
            ESP_LOGE(TAG, "TCP send error: errno %d", errno);
            return ESP_FAIL;
        }

        ctx->total_bytes += r;
        ctx->total_packets++;
        interval_bytes += r;

        /* interval 报告 */
        if (now_us - ctx->last_report_time_us >= report_interval_us) {
            double start_sec = (double)interval_idx * ctx->config.report_interval_sec;
            double end_sec = start_sec + ctx->config.report_interval_sec;
            double dt = (double)(now_us - ctx->last_report_time_us) / 1000000.0;
            double mbps = (dt > 0.001) ? (double)interval_bytes * 8.0 / dt / 1000000.0 : 0;

            iperf3_report_interval(ctx, start_sec, end_sec, interval_bytes, mbps);

            interval_bytes = 0;
            interval_idx++;
            ctx->last_report_time_us = now_us;
            ctx->interval_count++;

            /* 回调通知 */
            if (ctx->config.state_callback != NULL) {
                ctx->config.state_callback(ctx->session_id, OTOOL_IPERF3_STATE_RUNNING,
                                            ctx->config.user_ctx);
            }
        }
    }

    return ESP_OK;
}

/* ---- UDP 客户端发送 ---- */

esp_err_t iperf3_udp_client_run(iperf3_client_ctx_t *ctx)
{
    int blksize = ctx->blksize;
    if (blksize <= 0) {
        blksize = IPERF3_DEFAULT_UDP_BLKSIZE;
    }
    if (blksize < 16) {
        blksize = 16; /* 最少要放下 sec + usec + pcount */
    }

    ctx->send_buf = (uint8_t *)malloc(blksize);
    if (ctx->send_buf == NULL) {
        ESP_LOGE(TAG, "Failed to allocate UDP send buffer (%d)", blksize);
        return ESP_ERR_NO_MEM;
    }
    memset(ctx->send_buf, 0, blksize);

    int64_t duration_us = (int64_t)ctx->config.duration_sec * 1000000;
    int64_t report_interval_us = (int64_t)ctx->config.report_interval_sec * 1000000;

    /* 计算发包间隔 */
    int64_t bitrate = ctx->config.target_bitrate_bps;
    if (bitrate <= 0) {
        bitrate = 1000000; /* 默认 1 Mbps */
    }
    /* pacing: 每个包的间隔微秒数 */
    double pkt_interval_us = (double)blksize * 8.0 / (double)bitrate * 1000000.0;

    ctx->start_time_us = iperf3_time_us();
    ctx->last_report_time_us = ctx->start_time_us;
    ctx->udp_seq = 0;

    uint64_t interval_bytes = 0;
    uint32_t interval_idx = 0;
    int64_t next_send_us = ctx->start_time_us;

    ESP_LOGI(TAG, "UDP client sending, blksize=%d, bitrate=%lld bps, pkt_interval=%.0f us",
             blksize, (long long)bitrate, pkt_interval_us);

    while (!ctx->stop_requested) {
        int64_t now_us = iperf3_time_us();
        int64_t elapsed_us = now_us - ctx->start_time_us;

        if (elapsed_us >= duration_us) {
            break;
        }

        /* pacing 等待 */
        if (now_us < next_send_us) {
            int64_t wait_us = next_send_us - now_us;
            if (wait_us > 1000) {
                vTaskDelay(pdMS_TO_TICKS(wait_us / 1000));
            }
            continue;
        }

        ctx->udp_seq++;

        /* 填写 UDP 包头：sec(4) + usec(4) + pcount(4) */
        uint32_t sec = htonl((uint32_t)(now_us / 1000000));
        uint32_t usec = htonl((uint32_t)(now_us % 1000000));
        uint32_t pcount = htonl(ctx->udp_seq);

        memcpy(ctx->send_buf + 0, &sec, 4);
        memcpy(ctx->send_buf + 4, &usec, 4);
        memcpy(ctx->send_buf + 8, &pcount, 4);

        int r = send(ctx->data_sock, ctx->send_buf, blksize, 0);
        if (r < 0) {
            if (errno == EINTR || errno == EAGAIN || errno == ENOMEM || errno == ENOBUFS) {
                vTaskDelay(1);
                next_send_us = iperf3_time_us();
                continue;
            }
            ESP_LOGE(TAG, "UDP send error: errno %d", errno);
            return ESP_FAIL;
        }

        ctx->total_bytes += r;
        ctx->total_packets++;
        interval_bytes += r;

        next_send_us += (int64_t)pkt_interval_us;

        /* interval 报告 */
        if (now_us - ctx->last_report_time_us >= report_interval_us) {
            double start_sec = (double)interval_idx * ctx->config.report_interval_sec;
            double end_sec = start_sec + ctx->config.report_interval_sec;
            double dt = (double)(now_us - ctx->last_report_time_us) / 1000000.0;
            double mbps = (dt > 0.001) ? (double)interval_bytes * 8.0 / dt / 1000000.0 : 0;

            iperf3_report_interval(ctx, start_sec, end_sec, interval_bytes, mbps);

            interval_bytes = 0;
            interval_idx++;
            ctx->last_report_time_us = now_us;
            ctx->interval_count++;

            if (ctx->config.state_callback != NULL) {
                ctx->config.state_callback(ctx->session_id, OTOOL_IPERF3_STATE_RUNNING,
                                            ctx->config.user_ctx);
            }
        }
    }

    return ESP_OK;
}

/* ---- 客户端状态机 ---- */

static esp_err_t iperf3_client_run_protocol(iperf3_client_ctx_t *ctx)
{
    esp_err_t ret;
    bool done = false;
    bool test_ran = false;

    while (!done && !ctx->stop_requested) {
        int8_t state = 0;
        ret = iperf3_ctrl_recv_state(ctx, &state);
        if (ret != ESP_OK) {
            ESP_LOGE(TAG, "Lost control connection");
            return ret;
        }

        ctx->server_state = state;

        switch (state) {
        case IPERF3_PARAM_EXCHANGE:
            ESP_LOGI(TAG, "State: PARAM_EXCHANGE");
            ret = iperf3_send_parameters(ctx);
            if (ret != ESP_OK) {
                ESP_LOGE(TAG, "Failed to send parameters");
                return ret;
            }
            break;

        case IPERF3_CREATE_STREAMS:
            ESP_LOGI(TAG, "State: CREATE_STREAMS");
            ret = iperf3_stream_connect(ctx);
            if (ret != ESP_OK) {
                ESP_LOGE(TAG, "Failed to create data stream");
                return ret;
            }
            break;

        case IPERF3_TEST_START:
            ESP_LOGI(TAG, "State: TEST_START");
            /* 准备开始测试 */
            break;

        case IPERF3_TEST_RUNNING:
            ESP_LOGI(TAG, "State: TEST_RUNNING");
            test_ran = true;

            if (ctx->config.mode == OTOOL_IPERF3_MODE_TCP_CLIENT) {
                ret = iperf3_tcp_client_run(ctx);
            } else {
                ret = iperf3_udp_client_run(ctx);
            }

            if (ret != ESP_OK && !ctx->stop_requested) {
                ESP_LOGE(TAG, "Data transfer failed: %s", esp_err_to_name(ret));
            }

            /* 发送 TEST_END 给服务端 */
            ESP_LOGI(TAG, "Sending TEST_END");
            iperf3_ctrl_send_state(ctx, IPERF3_TEST_END);
            break;

        case IPERF3_EXCHANGE_RESULTS:
            ESP_LOGI(TAG, "State: EXCHANGE_RESULTS");
            ret = iperf3_send_results(ctx);
            if (ret != ESP_OK) {
                ESP_LOGW(TAG, "Failed to send results");
            }
            ret = iperf3_recv_results(ctx);
            if (ret != ESP_OK) {
                ESP_LOGW(TAG, "Failed to receive server results");
            }
            break;

        case IPERF3_DISPLAY_RESULTS:
            ESP_LOGI(TAG, "State: DISPLAY_RESULTS");
            if (test_ran) {
                iperf3_report_summary(ctx);
            }
            /* iperf3 协议规范：客户端收到 DISPLAY_RESULTS 后
             * 需向服务端发送 IPERF_DONE，服务端才会退出主循环。
             * 不等待服务端发来 IPERF_DONE，那是客户端的职责。 */
            ESP_LOGI(TAG, "Sending IPERF_DONE to server");
            iperf3_ctrl_send_state(ctx, IPERF3_IPERF_DONE);
            done = true;
            break;

        case IPERF3_IPERF_DONE:
            /* 通常不应由服务端发来，保留作安全回退 */
            ESP_LOGI(TAG, "State: IPERF_DONE (unexpected from server)");
            done = true;
            break;

        case IPERF3_SERVER_TERMINATE:
            ESP_LOGW(TAG, "Server terminated connection");
            return ESP_ERR_INVALID_STATE;

        case IPERF3_ACCESS_DENIED:
            ESP_LOGE(TAG, "Server access denied (busy)");
            return ESP_ERR_INVALID_STATE;

        case IPERF3_SERVER_ERROR: {
            /* 服务端发送：4字节 i_errno (htonl) + 4字节 errno (htonl) */
            int32_t srv_errno = 0, srv_sys_errno = 0;
            iperf3_nread(ctx->ctrl_sock, &srv_errno, 4, IPERF3_CTRL_RECV_TIMEOUT_MS);
            iperf3_nread(ctx->ctrl_sock, &srv_sys_errno, 4, IPERF3_CTRL_RECV_TIMEOUT_MS);
            ESP_LOGE(TAG, "Server error: i_errno=%ld, errno=%ld",
                     (long)ntohl((uint32_t)srv_errno),
                     (long)ntohl((uint32_t)srv_sys_errno));
            return ESP_FAIL;
        }

        default:
            ESP_LOGW(TAG, "Unknown server state: %d", state);
            break;
        }
    }

    return ESP_OK;
}

/* ---- FreeRTOS 任务入口 ---- */

void iperf3_client_task(void *arg)
{
    iperf3_client_ctx_t *ctx = (iperf3_client_ctx_t *)arg;
    esp_err_t ret;

    ctx->running = true;

    /* 通知回调：正在启动 */
    if (ctx->config.state_callback != NULL) {
        ctx->config.state_callback(ctx->session_id, OTOOL_IPERF3_STATE_STARTING,
                                    ctx->config.user_ctx);
    }

    /* 1. 建立控制通道 */
    ret = iperf3_ctrl_connect(ctx);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "Control channel connect failed: %s", esp_err_to_name(ret));
        goto cleanup;
    }

    /* 通知回调：正在运行 */
    if (ctx->config.state_callback != NULL) {
        ctx->config.state_callback(ctx->session_id, OTOOL_IPERF3_STATE_RUNNING,
                                    ctx->config.user_ctx);
    }

    /* 2. 执行协议状态机 */
    ret = iperf3_client_run_protocol(ctx);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "Protocol execution failed: %s", esp_err_to_name(ret));
    }

cleanup:
    /* 关闭套接字 */
    if (ctx->data_sock >= 0) {
        close(ctx->data_sock);
        ctx->data_sock = -1;
    }
    if (ctx->ctrl_sock >= 0) {
        close(ctx->ctrl_sock);
        ctx->ctrl_sock = -1;
    }

    ctx->running = false;

    /* 通知回调：已停止 */
    if (ctx->config.state_callback != NULL) {
        ctx->config.state_callback(ctx->session_id, OTOOL_IPERF3_STATE_IDLE,
                                    ctx->config.user_ctx);
    }

    /* 释放信号量，通知 stop 等待方 */
    if (ctx->done_sem != NULL) {
        xSemaphoreGive(ctx->done_sem);
    }

    ESP_LOGI(TAG, "Client task exiting");
    return;
}
