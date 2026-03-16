/*
 * SPDX-FileCopyrightText: 2024-2025 onexs-xsi
 *
 * SPDX-License-Identifier: MIT
 */

/*
 * basic_client_example.c
 *
 * Demonstrates otool_esp_iperf3_component: connect to WiFi, then run
 * an iperf3 TCP or UDP client session against a PC iperf3 server.
 *
 * Build config (menuconfig or -D flags):
 *   EXAMPLE_WIFI_SSID      – WiFi SSID
 *   EXAMPLE_WIFI_PASSWORD  – WiFi password
 *   EXAMPLE_IPERF3_SERVER_IP – iperf3 server IPv4 address
 *   EXAMPLE_IPERF3_MODE    – 0 = TCP, 1 = UDP
 */

#include <string.h>
#include <inttypes.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/event_groups.h"

#include "esp_err.h"
#include "esp_log.h"
#include "esp_wifi.h"
#include "esp_event.h"
#include "nvs_flash.h"

#include "otool_iperf3.h"

/* ---- Compile-time defaults (override via Kconfig or -D) ---- */

#ifndef EXAMPLE_WIFI_SSID
#define EXAMPLE_WIFI_SSID      "your_ssid"
#endif

#ifndef EXAMPLE_WIFI_PASSWORD
#define EXAMPLE_WIFI_PASSWORD  "your_password"
#endif

#ifndef EXAMPLE_IPERF3_SERVER_IP
#define EXAMPLE_IPERF3_SERVER_IP  "192.168.1.100"
#endif

/* 0 = TCP client, 1 = UDP client */
#ifndef EXAMPLE_IPERF3_MODE
#define EXAMPLE_IPERF3_MODE  0
#endif

/* UDP only: target bitrate in bps (default 10 Mbps) */
#ifndef EXAMPLE_IPERF3_UDP_BITRATE_BPS
#define EXAMPLE_IPERF3_UDP_BITRATE_BPS  (10 * 1000 * 1000)
#endif

/* Test duration in seconds */
#ifndef EXAMPLE_IPERF3_DURATION_SEC
#define EXAMPLE_IPERF3_DURATION_SEC  10
#endif

static const char *TAG = "iperf3_example";

/* ---- WiFi connection helpers ---- */

#define WIFI_CONNECTED_BIT  BIT0
#define WIFI_FAIL_BIT       BIT1
#define WIFI_MAX_RETRY      5

static EventGroupHandle_t s_wifi_event_group;
static int s_wifi_retry = 0;

static void wifi_event_handler(void *arg, esp_event_base_t event_base,
                               int32_t event_id, void *event_data)
{
    if (event_base == WIFI_EVENT && event_id == WIFI_EVENT_STA_START) {
        esp_wifi_connect();
    } else if (event_base == WIFI_EVENT && event_id == WIFI_EVENT_STA_DISCONNECTED) {
        if (s_wifi_retry < WIFI_MAX_RETRY) {
            esp_wifi_connect();
            s_wifi_retry++;
            ESP_LOGW(TAG, "Retrying WiFi connection (%d/%d)...", s_wifi_retry, WIFI_MAX_RETRY);
        } else {
            xEventGroupSetBits(s_wifi_event_group, WIFI_FAIL_BIT);
        }
    } else if (event_base == IP_EVENT && event_id == IP_EVENT_STA_GOT_IP) {
        ip_event_got_ip_t *event = (ip_event_got_ip_t *)event_data;
        ESP_LOGI(TAG, "Got IP: " IPSTR, IP2STR(&event->ip_info.ip));
        s_wifi_retry = 0;
        xEventGroupSetBits(s_wifi_event_group, WIFI_CONNECTED_BIT);
    }
}

static esp_err_t wifi_connect(const char *ssid, const char *password)
{
    s_wifi_event_group = xEventGroupCreate();

    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    esp_netif_create_default_wifi_sta();

    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&cfg));

    esp_event_handler_instance_t inst_any, inst_got_ip;
    ESP_ERROR_CHECK(esp_event_handler_instance_register(WIFI_EVENT, ESP_EVENT_ANY_ID,
                                                        &wifi_event_handler, NULL, &inst_any));
    ESP_ERROR_CHECK(esp_event_handler_instance_register(IP_EVENT, IP_EVENT_STA_GOT_IP,
                                                        &wifi_event_handler, NULL, &inst_got_ip));

    wifi_config_t wifi_config = {};
    strlcpy((char *)wifi_config.sta.ssid,     ssid,     sizeof(wifi_config.sta.ssid));
    strlcpy((char *)wifi_config.sta.password, password, sizeof(wifi_config.sta.password));
    wifi_config.sta.threshold.authmode = WIFI_AUTH_WPA2_PSK;

    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &wifi_config));
    ESP_ERROR_CHECK(esp_wifi_start());

    ESP_LOGI(TAG, "Connecting to '%s'...", ssid);
    EventBits_t bits = xEventGroupWaitBits(s_wifi_event_group,
                                           WIFI_CONNECTED_BIT | WIFI_FAIL_BIT,
                                           pdFALSE, pdFALSE,
                                           pdMS_TO_TICKS(30000));

    esp_event_handler_instance_unregister(IP_EVENT, IP_EVENT_STA_GOT_IP, inst_got_ip);
    esp_event_handler_instance_unregister(WIFI_EVENT, ESP_EVENT_ANY_ID, inst_any);

    if (bits & WIFI_CONNECTED_BIT) {
        ESP_LOGI(TAG, "WiFi connected");
        return ESP_OK;
    }

    ESP_LOGE(TAG, "WiFi connection failed");
    return ESP_FAIL;
}

/* ---- iperf3 state callback ---- */

static void iperf3_state_cb(otool_iperf3_session_id_t session_id,
                            otool_iperf3_state_t state, void *user_ctx)
{
    ESP_LOGI(TAG, "iperf3 session %" PRId32 " state -> %s",
             (int32_t)session_id, otool_iperf3_state_to_string(state));
}

/* ---- Main ---- */

void app_main(void)
{
    /* Initialize NVS (required by WiFi) */
    esp_err_t ret = nvs_flash_init();
    if (ret == ESP_ERR_NVS_NO_FREE_PAGES || ret == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        ret = nvs_flash_init();
    }
    ESP_ERROR_CHECK(ret);

    /* Connect to WiFi */
    if (wifi_connect(EXAMPLE_WIFI_SSID, EXAMPLE_WIFI_PASSWORD) != ESP_OK) {
        ESP_LOGE(TAG, "Cannot proceed without WiFi, halting.");
        while (1) { vTaskDelay(pdMS_TO_TICKS(5000)); }
    }

    /* Give the network stack a moment to settle */
    vTaskDelay(pdMS_TO_TICKS(1000));

    /* Build iperf3 config */
    otool_iperf3_mode_t mode = (EXAMPLE_IPERF3_MODE == 0)
        ? OTOOL_IPERF3_MODE_TCP_CLIENT
        : OTOOL_IPERF3_MODE_UDP_CLIENT;

    otool_iperf3_config_t cfg;
    otool_iperf3_get_default_config(&cfg, mode);

    cfg.server_ip          = EXAMPLE_IPERF3_SERVER_IP;
    cfg.duration_sec       = EXAMPLE_IPERF3_DURATION_SEC;
    cfg.state_callback     = iperf3_state_cb;

    if (mode == OTOOL_IPERF3_MODE_UDP_CLIENT) {
        cfg.target_bitrate_bps = EXAMPLE_IPERF3_UDP_BITRATE_BPS;
    }

    ESP_LOGI(TAG, "Starting iperf3 %s client -> %s:%u, duration=%"PRIu32"s",
             (mode == OTOOL_IPERF3_MODE_TCP_CLIENT) ? "TCP" : "UDP",
             cfg.server_ip, cfg.port, cfg.duration_sec);

    otool_iperf3_session_id_t session_id = 0;
    ret = otool_iperf3_start(&cfg, &session_id);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "Failed to start iperf3: %s", esp_err_to_name(ret));
        while (1) { vTaskDelay(pdMS_TO_TICKS(5000)); }
    }

    ESP_LOGI(TAG, "iperf3 test running (session %" PRId32 ")...", (int32_t)session_id);

    /* Poll until finished */
    while (otool_iperf3_is_running()) {
        vTaskDelay(pdMS_TO_TICKS(1000));
    }

    ESP_LOGI(TAG, "iperf3 test complete.");

    /* Idle */
    while (1) { vTaskDelay(pdMS_TO_TICKS(5000)); }
}
