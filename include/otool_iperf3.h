/*
 * SPDX-FileCopyrightText: 2024-2025 onexs-xsi
 *
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include "esp_err.h"
#include "otool_iperf3_types.h"

#ifdef __cplusplus
extern "C" {
#endif

void otool_iperf3_get_default_config(otool_iperf3_config_t *config, otool_iperf3_mode_t mode);

esp_err_t otool_iperf3_validate_config(const otool_iperf3_config_t *config);

esp_err_t otool_iperf3_start(const otool_iperf3_config_t *config, otool_iperf3_session_id_t *session_id);

esp_err_t otool_iperf3_request_stop(otool_iperf3_session_id_t session_id);

esp_err_t otool_iperf3_stop(otool_iperf3_session_id_t session_id);

bool otool_iperf3_is_running(void);

otool_iperf3_state_t otool_iperf3_get_state(void);

const char *otool_iperf3_mode_to_string(otool_iperf3_mode_t mode);

const char *otool_iperf3_state_to_string(otool_iperf3_state_t state);

#ifdef __cplusplus
}
#endif