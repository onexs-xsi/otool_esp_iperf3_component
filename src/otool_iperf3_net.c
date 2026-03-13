/*
 * otool_iperf3_net.c
 *
 * iperf3 网络 I/O 工具函数与协议层实现。
 * 包含：cookie 生成、控制通道连接、JSON 参数交换、数据流创建。
 */

#include "otool_iperf3_internal.h"

#include <string.h>
#include <errno.h>
#include <stdlib.h>

#include <sys/socket.h>
#include <arpa/inet.h>
#include <netinet/tcp.h>
#include <unistd.h>
#include <fcntl.h>

#include "esp_log.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "cJSON.h"

static const char *TAG = "iperf3_net";

/* ---- 时间工具 ---- */

int64_t iperf3_time_us(void)
{
    return esp_timer_get_time();
}

/* ---- 底层 I/O ---- */

int iperf3_nread(int fd, void *buf, size_t count, int timeout_ms)
{
    uint8_t *p = (uint8_t *)buf;
    size_t nleft = count;
    int64_t deadline_us = iperf3_time_us() + (int64_t)timeout_ms * 1000;

    while (nleft > 0) {
        /* 用 select 做超时控制 */
        fd_set rset;
        FD_ZERO(&rset);
        FD_SET(fd, &rset);

        int64_t remain_us = deadline_us - iperf3_time_us();
        if (remain_us <= 0) {
            return (int)(count - nleft);
        }

        struct timeval tv;
        tv.tv_sec = (long)(remain_us / 1000000);
        tv.tv_usec = (long)(remain_us % 1000000);

        int sel = select(fd + 1, &rset, NULL, NULL, &tv);
        if (sel < 0) {
            if (errno == EINTR) {
                continue;
            }
            return -1;
        }
        if (sel == 0) {
            /* 超时 */
            return (int)(count - nleft);
        }

        int r = recv(fd, p, nleft, 0);
        if (r < 0) {
            if (errno == EINTR || errno == EAGAIN) {
                continue;
            }
            return -1;
        }
        if (r == 0) {
            /* 对端关闭 */
            return (int)(count - nleft);
        }
        p += r;
        nleft -= r;
    }

    return (int)count;
}

int iperf3_nwrite(int fd, const void *buf, size_t count)
{
    const uint8_t *p = (const uint8_t *)buf;
    size_t nleft = count;

    while (nleft > 0) {
        int r = send(fd, p, nleft, 0);
        if (r < 0) {
            if (errno == EINTR || errno == EAGAIN) {
                continue;
            }
            return -1;
        }
        if (r == 0) {
            return (int)(count - nleft);
        }
        p += r;
        nleft -= r;
    }

    return (int)count;
}

/* ---- JSON I/O ----
 * iperf3 协议的 JSON 帧格式：4 字节网络序长度 + JSON 文本（无 NUL） */

esp_err_t iperf3_json_read(int fd, char *buf, size_t buf_size, int timeout_ms)
{
    uint32_t len_net = 0;
    int r = iperf3_nread(fd, &len_net, 4, timeout_ms);
    if (r != 4) {
        ESP_LOGE(TAG, "json_read: failed to read length prefix (%d)", r);
        return ESP_FAIL;
    }

    uint32_t json_len = ntohl(len_net);
    if (json_len == 0 || json_len >= buf_size) {
        ESP_LOGE(TAG, "json_read: invalid length %lu (buf=%u)", (unsigned long)json_len, (unsigned)buf_size);
        return ESP_ERR_NO_MEM;
    }

    r = iperf3_nread(fd, buf, json_len, timeout_ms);
    if (r != (int)json_len) {
        ESP_LOGE(TAG, "json_read: short read %d/%lu", r, (unsigned long)json_len);
        return ESP_FAIL;
    }

    buf[json_len] = '\0';
    return ESP_OK;
}

esp_err_t iperf3_json_write(int fd, const char *json_str)
{
    uint32_t json_len = (uint32_t)strlen(json_str);
    uint32_t len_net = htonl(json_len);

    if (iperf3_nwrite(fd, &len_net, 4) != 4) {
        ESP_LOGE(TAG, "json_write: failed to write length prefix");
        return ESP_FAIL;
    }

    if (iperf3_nwrite(fd, json_str, json_len) != (int)json_len) {
        ESP_LOGE(TAG, "json_write: failed to write json body");
        return ESP_FAIL;
    }

    return ESP_OK;
}

/* ---- Cookie 生成 ---- */

void iperf3_make_cookie(char *cookie)
{
    static const char rndchars[] = "abcdefghijklmnopqrstuvwxyz234567";
    uint8_t entropy[IPERF3_COOKIE_SIZE];

    esp_fill_random(entropy, sizeof(entropy));

    for (int i = 0; i < IPERF3_COOKIE_SIZE - 1; i++) {
        cookie[i] = rndchars[entropy[i] % (sizeof(rndchars) - 1)];
    }
    cookie[IPERF3_COOKIE_SIZE - 1] = '\0';
}

/* ---- 控制通道 ---- */

esp_err_t iperf3_ctrl_connect(iperf3_client_ctx_t *ctx)
{
    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons(ctx->config.port);

    if (inet_pton(AF_INET, ctx->config.server_ip, &addr.sin_addr) != 1) {
        ESP_LOGE(TAG, "Invalid server IP: %s", ctx->config.server_ip);
        return ESP_ERR_INVALID_ARG;
    }

    int fd = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (fd < 0) {
        ESP_LOGE(TAG, "socket() failed: errno %d", errno);
        return ESP_FAIL;
    }

    /* TCP_NODELAY 减少控制通道延迟 */
    int opt = 1;
    setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &opt, sizeof(opt));

    /* 连接超时控制：先设非阻塞，connect + select，再设回阻塞 */
    int flags = fcntl(fd, F_GETFL, 0);
    fcntl(fd, F_SETFL, flags | O_NONBLOCK);

    int rc = connect(fd, (struct sockaddr *)&addr, sizeof(addr));
    if (rc < 0 && errno != EINPROGRESS) {
        ESP_LOGE(TAG, "connect() failed: errno %d", errno);
        close(fd);
        return ESP_FAIL;
    }

    if (rc < 0) {
        /* 等待连接完成 */
        fd_set wset;
        FD_ZERO(&wset);
        FD_SET(fd, &wset);
        struct timeval tv = {
            .tv_sec = IPERF3_CONNECT_TIMEOUT_MS / 1000,
            .tv_usec = (IPERF3_CONNECT_TIMEOUT_MS % 1000) * 1000,
        };

        int sel = select(fd + 1, NULL, &wset, NULL, &tv);
        if (sel <= 0) {
            ESP_LOGE(TAG, "connect() timeout");
            close(fd);
            return ESP_ERR_TIMEOUT;
        }

        int so_err = 0;
        socklen_t slen = sizeof(so_err);
        getsockopt(fd, SOL_SOCKET, SO_ERROR, &so_err, &slen);
        if (so_err != 0) {
            ESP_LOGE(TAG, "connect() async failed: %d", so_err);
            close(fd);
            return ESP_FAIL;
        }
    }

    /* 恢复阻塞模式 */
    fcntl(fd, F_SETFL, flags);

    ctx->ctrl_sock = fd;

    /* 生成并发送 cookie */
    iperf3_make_cookie(ctx->cookie);
    if (iperf3_nwrite(fd, ctx->cookie, IPERF3_COOKIE_SIZE) != IPERF3_COOKIE_SIZE) {
        ESP_LOGE(TAG, "Failed to send cookie");
        close(fd);
        ctx->ctrl_sock = -1;
        return ESP_FAIL;
    }

    ESP_LOGI(TAG, "Control channel connected to %s:%u", ctx->config.server_ip, ctx->config.port);
    return ESP_OK;
}

esp_err_t iperf3_ctrl_recv_state(iperf3_client_ctx_t *ctx, int8_t *state)
{
    int r = iperf3_nread(ctx->ctrl_sock, state, 1, IPERF3_CTRL_RECV_TIMEOUT_MS);
    if (r != 1) {
        ESP_LOGE(TAG, "Failed to read server state (%d)", r);
        return ESP_FAIL;
    }
    return ESP_OK;
}

esp_err_t iperf3_ctrl_send_state(iperf3_client_ctx_t *ctx, int8_t state)
{
    if (iperf3_nwrite(ctx->ctrl_sock, &state, 1) != 1) {
        ESP_LOGE(TAG, "Failed to send state %d", state);
        return ESP_FAIL;
    }
    return ESP_OK;
}

/* ---- 参数交换 ---- */

esp_err_t iperf3_send_parameters(iperf3_client_ctx_t *ctx)
{
    cJSON *j = cJSON_CreateObject();
    if (j == NULL) {
        return ESP_ERR_NO_MEM;
    }

    bool is_udp = (ctx->config.mode == OTOOL_IPERF3_MODE_UDP_CLIENT);

    /* 协议类型 */
    if (is_udp) {
        cJSON_AddTrueToObject(j, "udp");
    } else {
        cJSON_AddTrueToObject(j, "tcp");
    }

    /* 基本参数 */
    cJSON_AddNumberToObject(j, "omit", 0);
    cJSON_AddNumberToObject(j, "time", (double)ctx->config.duration_sec);
    cJSON_AddNumberToObject(j, "parallel", 1);

    /* block size */
    int blksize;
    if (ctx->config.buffer_len > 0) {
        blksize = (int)ctx->config.buffer_len;
    } else {
        blksize = is_udp ? IPERF3_DEFAULT_UDP_BLKSIZE : IPERF3_DEFAULT_TCP_BLKSIZE;
    }
    ctx->blksize = blksize;
    cJSON_AddNumberToObject(j, "len", (double)blksize);

    /* 带宽限制（仅 UDP 时有意义） */
    if (ctx->config.target_bitrate_bps > 0) {
        cJSON_AddNumberToObject(j, "bandwidth", (double)ctx->config.target_bitrate_bps);
    } else if (is_udp) {
        /* UDP 默认 1 Mbps */
        cJSON_AddNumberToObject(j, "bandwidth", 1000000.0);
    }

    /* TOS */
    if (ctx->config.tos > 0) {
        cJSON_AddNumberToObject(j, "TOS", (double)ctx->config.tos);
    }

    /* 客户端版本信息 */
    cJSON_AddStringToObject(j, "client_version", "otool-iperf3-esp 0.1");

    char *json_str = cJSON_PrintUnformatted(j);
    cJSON_Delete(j);

    if (json_str == NULL) {
        return ESP_ERR_NO_MEM;
    }

    ESP_LOGD(TAG, "send params: %s", json_str);
    esp_err_t ret = iperf3_json_write(ctx->ctrl_sock, json_str);
    cJSON_free(json_str);

    return ret;
}

esp_err_t iperf3_recv_results(iperf3_client_ctx_t *ctx)
{
    char *buf = (char *)malloc(IPERF3_JSON_BUF_SIZE);
    if (buf == NULL) {
        return ESP_ERR_NO_MEM;
    }

    esp_err_t ret = iperf3_json_read(ctx->ctrl_sock, buf, IPERF3_JSON_BUF_SIZE,
                                      IPERF3_CTRL_RECV_TIMEOUT_MS);
    if (ret != ESP_OK) {
        free(buf);
        return ret;
    }

    ESP_LOGD(TAG, "server results: %s", buf);

    /* 解析服务端结果，目前仅输出日志，不做深入处理 */
    cJSON *j = cJSON_Parse(buf);
    free(buf);

    if (j == NULL) {
        ESP_LOGW(TAG, "Failed to parse server results JSON");
        return ESP_OK; /* 不阻断流程 */
    }

    cJSON *cpu = cJSON_GetObjectItem(j, "cpu_util_total");
    if (cpu != NULL && cJSON_IsNumber(cpu)) {
        ESP_LOGI(TAG, "Server CPU: %.1f%%", cpu->valuedouble);
    }

    cJSON_Delete(j);
    return ESP_OK;
}

esp_err_t iperf3_send_results(iperf3_client_ctx_t *ctx)
{
    cJSON *j = cJSON_CreateObject();
    if (j == NULL) {
        return ESP_ERR_NO_MEM;
    }

    /* CPU 占用（ESP 端简化为 0） */
    cJSON_AddNumberToObject(j, "cpu_util_total", 0);
    cJSON_AddNumberToObject(j, "cpu_util_user", 0);
    cJSON_AddNumberToObject(j, "cpu_util_system", 0);
    cJSON_AddNumberToObject(j, "sender_has_retransmits", 0);

    /* 流结果 */
    cJSON *streams = cJSON_AddArrayToObject(j, "streams");
    cJSON *s = cJSON_CreateObject();
    cJSON_AddNumberToObject(s, "id", 1);
    cJSON_AddNumberToObject(s, "bytes", (double)ctx->total_bytes);
    cJSON_AddNumberToObject(s, "retransmits", 0);
    cJSON_AddNumberToObject(s, "jitter", ctx->udp_jitter);
    cJSON_AddNumberToObject(s, "errors", (double)ctx->udp_lost);
    cJSON_AddNumberToObject(s, "packets", (double)ctx->total_packets);
    cJSON_AddItemToArray(streams, s);

    char *json_str = cJSON_PrintUnformatted(j);
    cJSON_Delete(j);

    if (json_str == NULL) {
        return ESP_ERR_NO_MEM;
    }

    ESP_LOGD(TAG, "send results: %s", json_str);
    esp_err_t ret = iperf3_json_write(ctx->ctrl_sock, json_str);
    cJSON_free(json_str);

    return ret;
}

/* ---- 数据流连接 ---- */

esp_err_t iperf3_stream_connect(iperf3_client_ctx_t *ctx)
{
    bool is_udp = (ctx->config.mode == OTOOL_IPERF3_MODE_UDP_CLIENT);

    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons(ctx->config.port);
    inet_pton(AF_INET, ctx->config.server_ip, &addr.sin_addr);

    int sock_type = is_udp ? SOCK_DGRAM : SOCK_STREAM;
    int protocol = is_udp ? IPPROTO_UDP : IPPROTO_TCP;

    int fd = socket(AF_INET, sock_type, protocol);
    if (fd < 0) {
        ESP_LOGE(TAG, "data socket() failed: errno %d", errno);
        return ESP_FAIL;
    }

    if (!is_udp) {
        int opt = 1;
        setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &opt, sizeof(opt));
    }

    if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        ESP_LOGE(TAG, "data connect() failed: errno %d", errno);
        close(fd);
        return ESP_FAIL;
    }

    /* 发送 cookie 以关联到控制通道 */
    if (is_udp) {
        /* UDP：发送连接消息 */
        uint32_t connect_msg = htonl(IPERF3_UDP_CONNECT_MSG);
        if (send(fd, &connect_msg, sizeof(connect_msg), 0) != sizeof(connect_msg)) {
            ESP_LOGE(TAG, "UDP connect msg send failed");
            close(fd);
            return ESP_FAIL;
        }

        /* 等待回复 */
        uint32_t reply = 0;
        int r = iperf3_nread(fd, &reply, sizeof(reply), IPERF3_CONNECT_TIMEOUT_MS);
        if (r != (int)sizeof(reply)) {
            ESP_LOGE(TAG, "UDP connect reply timeout");
            close(fd);
            return ESP_FAIL;
        }

        reply = ntohl(reply);
        if (reply != IPERF3_UDP_CONNECT_REPLY && reply != 0x39383736) {
            ESP_LOGE(TAG, "UDP connect reply mismatch: 0x%08lx", (unsigned long)reply);
            close(fd);
            return ESP_FAIL;
        }
    } else {
        /* TCP：发送 cookie 认证 */
        if (iperf3_nwrite(fd, ctx->cookie, IPERF3_COOKIE_SIZE) != IPERF3_COOKIE_SIZE) {
            ESP_LOGE(TAG, "data stream cookie send failed");
            close(fd);
            return ESP_FAIL;
        }
    }

    ctx->data_sock = fd;
    ESP_LOGI(TAG, "%s data stream connected", is_udp ? "UDP" : "TCP");
    return ESP_OK;
}

