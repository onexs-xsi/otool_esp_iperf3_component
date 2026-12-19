/*
 * SPDX-FileCopyrightText: 2024-2025 onexs-xsi
 *
 * SPDX-License-Identifier: MIT
 */

#include "otool_iperf3.h"
#include "otool_iperf3_internal.h"

#include <sys/socket.h>
#include <arpa/inet.h>
#include <string.h>

#include "sdkconfig.h"

// Only the worker releases its context. Stop never waits on a worker-owned object.
static portMUX_TYPE lock = portMUX_INITIALIZER_UNLOCKED;
static iperf3_client_ctx_t *session;
static otool_iperf3_session_id_t last_id;
static otool_iperf3_state_t state;
static TaskHandle_t worker;
static char address[INET_ADDRSTRLEN];

static bool otool_iperf3_mode_is_client(otool_iperf3_mode_t mode)
{
    return mode == OTOOL_IPERF3_MODE_TCP_CLIENT || mode == OTOOL_IPERF3_MODE_UDP_CLIENT;
}

static bool otool_iperf3_mode_is_udp(otool_iperf3_mode_t mode)
{
    return mode == OTOOL_IPERF3_MODE_UDP_CLIENT || mode == OTOOL_IPERF3_MODE_UDP_SERVER;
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
    if (!config || (unsigned)config->mode > OTOOL_IPERF3_MODE_SERVER || !config->port ||
        !config->duration_sec || !config->report_interval_sec ||
        config->report_interval_sec > config->duration_sec || !config->buffer_len ||
        config->buffer_len > 262144 ||
        (otool_iperf3_mode_is_udp(config->mode) &&
         (config->buffer_len < 12 || config->buffer_len > 65507)))
        return ESP_ERR_INVALID_ARG;

    struct in_addr ip;
    if ((!config->server_ip && otool_iperf3_mode_is_client(config->mode)) ||
        (config->server_ip && (strlen(config->server_ip) >= sizeof(address) ||
                               inet_pton(AF_INET, config->server_ip, &ip) != 1)))
        return ESP_ERR_INVALID_ARG;
#ifndef CONFIG_OTOOL_IPERF3_ENABLE_TCP
    if (!otool_iperf3_mode_is_udp(config->mode)) return ESP_ERR_NOT_SUPPORTED;
#endif
#ifndef CONFIG_OTOOL_IPERF3_ENABLE_UDP
    if (otool_iperf3_mode_is_udp(config->mode) || config->mode == OTOOL_IPERF3_MODE_SERVER)
        return ESP_ERR_NOT_SUPPORTED;
#endif
    return ESP_OK;
}

static void notify(iperf3_client_ctx_t *ctx, otool_iperf3_state_t value)
{
    if (ctx->config.state_callback)
        ctx->config.state_callback(ctx->session_id, value, ctx->config.user_ctx);
}

void iperf3_mark_running(void)
{
    portENTER_CRITICAL(&lock);
    iperf3_client_ctx_t *ctx = state == OTOOL_IPERF3_STATE_STARTING ? session : NULL;
    if (ctx) state = OTOOL_IPERF3_STATE_RUNNING;
    portEXIT_CRITICAL(&lock);
    if (ctx) notify(ctx, OTOOL_IPERF3_STATE_RUNNING);
}

static void run(void *arg)
{
    iperf3_client_ctx_t *ctx = arg;
    portENTER_CRITICAL(&lock);
    worker = xTaskGetCurrentTaskHandle();
    portEXIT_CRITICAL(&lock);
    notify(ctx, OTOOL_IPERF3_STATE_STARTING);
    if (!ctx->stop_requested) {
        if (otool_iperf3_mode_is_client(ctx->config.mode)) iperf3_client_task(ctx);
        else iperf3_server_run(&ctx->config, &ctx->stop_requested, iperf3_mark_running);
    }
    if (ctx->stop_requested) notify(ctx, OTOOL_IPERF3_STATE_STOPPING);
    // Finish the last callback before stop() can return and its caller
    // can release user_ctx. A new session cannot overlap this callback.
    notify(ctx, OTOOL_IPERF3_STATE_IDLE);
    portENTER_CRITICAL(&lock);
    worker = NULL;
    session = NULL;
    state = OTOOL_IPERF3_STATE_IDLE;
    portEXIT_CRITICAL(&lock);
    iperf3_client_ctx_destroy(ctx);
    vTaskDelete(NULL);
}

esp_err_t otool_iperf3_start(const otool_iperf3_config_t *config, otool_iperf3_session_id_t *session_id)
{
    esp_err_t ret = otool_iperf3_validate_config(config);
    if (ret != ESP_OK) return ret;
    iperf3_client_ctx_t *ctx = iperf3_client_ctx_create(config, 0);
    if (!ctx) return ESP_ERR_NO_MEM;
    portENTER_CRITICAL(&lock);
    if (session) {
        portEXIT_CRITICAL(&lock);
        iperf3_client_ctx_destroy(ctx);
        return ESP_ERR_INVALID_STATE;
    }
    if (config->server_ip) {
        strcpy(address, config->server_ip);
        ctx->config.server_ip = address;
    }
    const otool_iperf3_session_id_t id = last_id == INT32_MAX ? 1 : last_id + 1;
    ctx->session_id = last_id = id;
    session = ctx;
    state = OTOOL_IPERF3_STATE_STARTING;
    portEXIT_CRITICAL(&lock);

    if (xTaskCreatePinnedToCore(run, "iperf3", IPERF3_CLIENT_TASK_STACK, ctx,
                                IPERF3_CLIENT_TASK_PRIO, NULL, 0) != pdPASS) {
        portENTER_CRITICAL(&lock);
        session = NULL;
        state = OTOOL_IPERF3_STATE_IDLE;
        portEXIT_CRITICAL(&lock);
        iperf3_client_ctx_destroy(ctx);
        return ESP_ERR_NO_MEM;
    }
    if (session_id) *session_id = id;
    return ESP_OK;
}

esp_err_t otool_iperf3_request_stop(otool_iperf3_session_id_t id)
{
    if (id <= 0) return ESP_ERR_INVALID_ARG;
    portENTER_CRITICAL(&lock);
    bool found = session && id == last_id;
    if (found) {
        state = OTOOL_IPERF3_STATE_STOPPING;
        session->stop_requested = true;
    }
    portEXIT_CRITICAL(&lock);
    return found ? ESP_OK : ESP_ERR_INVALID_STATE;
}

esp_err_t otool_iperf3_stop(otool_iperf3_session_id_t id)
{
    esp_err_t ret = otool_iperf3_request_stop(id);
    if (ret != ESP_OK) return ret;
    portENTER_CRITICAL(&lock);
    bool self = worker == xTaskGetCurrentTaskHandle();
    portEXIT_CRITICAL(&lock);
    if (self) return ESP_OK; // A callback cannot join its own task.
    int64_t deadline = iperf3_time_us() + 15000000;
    for (;;) {
        portENTER_CRITICAL(&lock);
        bool done = !session || id != last_id;
        portEXIT_CRITICAL(&lock);
        if (done) return ESP_OK;
        if (iperf3_time_us() >= deadline) return ESP_ERR_TIMEOUT;
        vTaskDelay(1);
    }
}

bool otool_iperf3_is_running(void)
{
    return otool_iperf3_get_state() != OTOOL_IPERF3_STATE_IDLE;
}

otool_iperf3_state_t otool_iperf3_get_state(void)
{
    portENTER_CRITICAL(&lock);
    otool_iperf3_state_t value = state;
    portEXIT_CRITICAL(&lock);
    return value;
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
        case OTOOL_IPERF3_MODE_SERVER:
            return "server";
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
