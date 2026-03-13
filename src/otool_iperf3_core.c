#include "otool_iperf3.h"
#include "otool_iperf3_internal.h"

#include <sys/socket.h>
#include <arpa/inet.h>
#include <string.h>

#include "esp_log.h"
#include "sdkconfig.h"

static const char *TAG = "iperf3";

/* 客户端任务栈和优先级 */
#define IPERF3_CLIENT_TASK_STACK    (8 * 1024)
#define IPERF3_CLIENT_TASK_PRIO     5

typedef struct {
    bool running;
    otool_iperf3_state_t state;
    otool_iperf3_session_id_t session_id;
    otool_iperf3_config_t config;
    iperf3_client_ctx_t *client_ctx;
} otool_iperf3_runtime_t;

static otool_iperf3_runtime_t s_runtime = {
    .running = false,
    .state = OTOOL_IPERF3_STATE_IDLE,
    .session_id = 0,
    .client_ctx = NULL,
};

static const char *s_pending_features[] = {
    "Add iperf3 server execution engine",
    "IPv6 support",
    "JSON output",
    "Console command integration",
    "Compatibility shim for current project iperf2-style entrypoints",
};

static bool otool_iperf3_mode_is_client(otool_iperf3_mode_t mode)
{
    return mode == OTOOL_IPERF3_MODE_TCP_CLIENT || mode == OTOOL_IPERF3_MODE_UDP_CLIENT;
}

static bool otool_iperf3_mode_is_udp(otool_iperf3_mode_t mode)
{
    return mode == OTOOL_IPERF3_MODE_UDP_CLIENT || mode == OTOOL_IPERF3_MODE_UDP_SERVER;
}

static bool otool_iperf3_mode_is_server(otool_iperf3_mode_t mode)
{
    return mode == OTOOL_IPERF3_MODE_TCP_SERVER || mode == OTOOL_IPERF3_MODE_UDP_SERVER;
}

void otool_iperf3_get_default_config(otool_iperf3_config_t *config, otool_iperf3_mode_t mode)
{
    if (config == NULL) {
        return;
    }

    memset(config, 0, sizeof(*config));
    config->mode = mode;
    config->port = CONFIG_OTOOL_IPERF3_DEFAULT_PORT;
    config->duration_sec = CONFIG_OTOOL_IPERF3_DEFAULT_DURATION_SEC;
    config->report_interval_sec = CONFIG_OTOOL_IPERF3_DEFAULT_REPORT_INTERVAL_SEC;
    config->buffer_len = otool_iperf3_mode_is_udp(mode) ?
        CONFIG_OTOOL_IPERF3_DEFAULT_UDP_BUFFER_LEN :
        CONFIG_OTOOL_IPERF3_DEFAULT_TCP_BUFFER_LEN;
    config->target_bitrate_bps = 0;
    config->tos = 0;
}

esp_err_t otool_iperf3_validate_config(const otool_iperf3_config_t *config)
{
    struct in_addr addr4;

    if (config == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    if (config->mode < OTOOL_IPERF3_MODE_TCP_CLIENT || config->mode > OTOOL_IPERF3_MODE_UDP_SERVER) {
        return ESP_ERR_INVALID_ARG;
    }

    if (config->port == 0) {
        return ESP_ERR_INVALID_ARG;
    }

    if (config->duration_sec == 0 || config->report_interval_sec == 0) {
        return ESP_ERR_INVALID_ARG;
    }

    if (config->report_interval_sec > config->duration_sec) {
        return ESP_ERR_INVALID_ARG;
    }

    if (config->buffer_len == 0) {
        return ESP_ERR_INVALID_ARG;
    }

    if (otool_iperf3_mode_is_server(config->mode)) {
        return ESP_ERR_NOT_SUPPORTED;
    }

    if (otool_iperf3_mode_is_client(config->mode)) {
        if (config->server_ip == NULL || config->server_ip[0] == '\0') {
            return ESP_ERR_INVALID_ARG;
        }

        if (inet_pton(AF_INET, config->server_ip, &addr4) != 1) {
            return ESP_ERR_INVALID_ARG;
        }
    }

    if (config->mode == OTOOL_IPERF3_MODE_TCP_CLIENT && !CONFIG_OTOOL_IPERF3_ENABLE_TCP) {
        return ESP_ERR_NOT_SUPPORTED;
    }

    if (config->mode == OTOOL_IPERF3_MODE_TCP_SERVER && !CONFIG_OTOOL_IPERF3_ENABLE_TCP) {
        return ESP_ERR_NOT_SUPPORTED;
    }

    if (config->mode == OTOOL_IPERF3_MODE_UDP_CLIENT && !CONFIG_OTOOL_IPERF3_ENABLE_UDP) {
        return ESP_ERR_NOT_SUPPORTED;
    }

    if (config->mode == OTOOL_IPERF3_MODE_UDP_SERVER && !CONFIG_OTOOL_IPERF3_ENABLE_UDP) {
        return ESP_ERR_NOT_SUPPORTED;
    }

    return ESP_OK;
}

/* 客户端任务包装：任务结束后更新 runtime 状态 */
static void iperf3_client_task_wrapper(void *arg)
{
    iperf3_client_ctx_t *ctx = (iperf3_client_ctx_t *)arg;
    iperf3_client_task(ctx);

    /* 任务结束，更新全局状态 */
    s_runtime.running = false;
    s_runtime.state = OTOOL_IPERF3_STATE_IDLE;

    /* 释放上下文 */
    if (s_runtime.client_ctx == ctx) {
        iperf3_client_ctx_destroy(ctx);
        s_runtime.client_ctx = NULL;
    }

    vTaskDelete(NULL);
}

esp_err_t otool_iperf3_start(const otool_iperf3_config_t *config, otool_iperf3_session_id_t *session_id)
{
    esp_err_t ret = otool_iperf3_validate_config(config);
    if (ret != ESP_OK) {
        return ret;
    }

    if (s_runtime.running) {
        return ESP_ERR_INVALID_STATE;
    }

    s_runtime.session_id++;
    s_runtime.config = *config;

    if (session_id != NULL) {
        *session_id = s_runtime.session_id;
    }

    /* 创建客户端上下文 */
    iperf3_client_ctx_t *ctx = iperf3_client_ctx_create(config, s_runtime.session_id);
    if (ctx == NULL) {
        ESP_LOGE(TAG, "Failed to create client context");
        return ESP_ERR_NO_MEM;
    }

    s_runtime.client_ctx = ctx;
    s_runtime.state = OTOOL_IPERF3_STATE_STARTING;
    s_runtime.running = true;

    /* 启动客户端任务 */
    BaseType_t xret = xTaskCreate(iperf3_client_task_wrapper,
                                   "iperf3_client",
                                   IPERF3_CLIENT_TASK_STACK,
                                   ctx,
                                   IPERF3_CLIENT_TASK_PRIO,
                                   &ctx->task_handle);
    if (xret != pdPASS) {
        ESP_LOGE(TAG, "Failed to create client task");
        s_runtime.running = false;
        s_runtime.state = OTOOL_IPERF3_STATE_IDLE;
        iperf3_client_ctx_destroy(ctx);
        s_runtime.client_ctx = NULL;
        return ESP_FAIL;
    }

    s_runtime.state = OTOOL_IPERF3_STATE_RUNNING;

    ESP_LOGI(TAG, "iperf3 %s client started, session=%ld",
             otool_iperf3_mode_to_string(config->mode),
             (long)s_runtime.session_id);
    return ESP_OK;
}

esp_err_t otool_iperf3_stop(otool_iperf3_session_id_t session_id)
{
    if (session_id <= 0) {
        return ESP_ERR_INVALID_ARG;
    }

    if (!s_runtime.running || session_id != s_runtime.session_id) {
        return ESP_ERR_INVALID_STATE;
    }

    iperf3_client_ctx_t *ctx = s_runtime.client_ctx;
    if (ctx != NULL) {
        ctx->stop_requested = true;
        s_runtime.state = OTOOL_IPERF3_STATE_STOPPING;
        ESP_LOGI(TAG, "Stop requested, waiting for client task...");

        /* 等待任务结束（最多 duration + 5 秒） */
        uint32_t timeout_ms = (ctx->config.duration_sec + 5) * 1000;
        if (ctx->done_sem != NULL) {
            xSemaphoreTake(ctx->done_sem, pdMS_TO_TICKS(timeout_ms));
        }
    }

    s_runtime.running = false;
    s_runtime.state = OTOOL_IPERF3_STATE_IDLE;
    return ESP_OK;
}

bool otool_iperf3_is_running(void)
{
    if (s_runtime.client_ctx != NULL) {
        return s_runtime.client_ctx->running;
    }
    return s_runtime.running;
}

otool_iperf3_state_t otool_iperf3_get_state(void)
{
    return s_runtime.state;
}

const char *otool_iperf3_mode_to_string(otool_iperf3_mode_t mode)
{
    switch (mode) {
        case OTOOL_IPERF3_MODE_TCP_CLIENT:
            return "tcp-client";
        case OTOOL_IPERF3_MODE_TCP_SERVER:
            return "tcp-server";
        case OTOOL_IPERF3_MODE_UDP_CLIENT:
            return "udp-client";
        case OTOOL_IPERF3_MODE_UDP_SERVER:
            return "udp-server";
        default:
            return "unknown";
    }
}

const char *otool_iperf3_state_to_string(otool_iperf3_state_t state)
{
    switch (state) {
        case OTOOL_IPERF3_STATE_IDLE:
            return "idle";
        case OTOOL_IPERF3_STATE_STARTING:
            return "starting";
        case OTOOL_IPERF3_STATE_RUNNING:
            return "running";
        case OTOOL_IPERF3_STATE_STOPPING:
            return "stopping";
        default:
            return "unknown";
    }
}

size_t otool_iperf3_get_pending_feature_count(void)
{
    return sizeof(s_pending_features) / sizeof(s_pending_features[0]);
}

const char *otool_iperf3_get_pending_feature(size_t index)
{
    if (index >= otool_iperf3_get_pending_feature_count()) {
        return NULL;
    }

    return s_pending_features[index];
}