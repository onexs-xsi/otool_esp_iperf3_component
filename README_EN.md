# otool_esp_iperf3_component

[![License: MIT](https://img.shields.io/badge/License-MIT-yellow.svg)](LICENSE)
[![ESP-IDF](https://img.shields.io/badge/ESP--IDF-%3E%3D5.5.3-blue)](https://docs.espressif.com/projects/esp-idf/en/stable/)

**Language:** [中文](README.md) | English (current)

---

An ESP-IDF component implementing the **iperf3 client and server protocols** for ESP32-series SoCs.
Runs throughput tests against a standard PC `iperf3 -s` server over WiFi (or any TCP/IP interface).

---

## Features

- **TCP client** — unlimited throughput, configurable block size
- **UDP client** — rate-controlled sending with pacing, configurable bitrate
- **iperf3 protocol compatible** — control channel handshake, JSON parameter exchange, results exchange
- **Async task** — asynchronous start and stop requests
- **State callback** — get notified on STARTING / RUNNING / IDLE transitions
- **Interval reports** — periodic throughput logs (configurable interval)
- **Summary report** — final transfer / bitrate / loss stats
- **Configurable via Kconfig** — port, duration, buffer size, etc.

## Requirements

- ESP-IDF **>= 5.5.3**
- ESP32-series SoC with WiFi (tested: ESP32-P4 + ESP32-C6 via esp-hosted, ESP32-S3)
- A machine running `iperf3 -s` reachable over the network

## Installation

### As a git submodule

```bash
git submodule add <repo-url> components/otool_esp_iperf3_component
git submodule update --init --recursive
```

### As a local component

Copy or clone the repository into your project's `components/` directory.

### idf_component.yml dependency

```yaml
dependencies:
  otool_esp_iperf3_component:
    path: components/otool_esp_iperf3_component
```

## Server

Start after obtaining a local IPv4 address. The component copies the address. One client or listener runs at a time. A listener accepts successive tests.

```c
#include "otool_iperf3.h"

esp_err_t start_server(const char *local_ipv4, otool_iperf3_session_id_t *id)
{
    otool_iperf3_config_t cfg;
    otool_iperf3_get_default_config(&cfg, OTOOL_IPERF3_MODE_SERVER);
    cfg.server_ip = local_ipv4;
    return otool_iperf3_start(&cfg, id);
}
```

- `OTOOL_IPERF3_MODE_SERVER` accepts TCP and UDP. Use `OTOOL_IPERF3_MODE_TCP_SERVER` or `OTOOL_IPERF3_MODE_UDP_SERVER` to restrict data transport. Control always uses TCP. A null address binds all local IPv4 interfaces. Use only on trusted networks because the service has no authentication.
- Wait for `RUNNING` after task creation. Bind failure returns to `IDLE`. On disconnect call `otool_iperf3_request_stop(id)` and restart with the new address after `IDLE`. Use `otool_iperf3_stop(id)` outside callbacks to wait for shutdown.
- Port 5201 by default. Supports one timed stream (1–300 seconds), reverse mode with `-R`, and 64-bit UDP counters. Excludes `--bidir`, `-O`, `-n`, `-k`, and parallel streams. TCP chunks are capped at 16 KiB. UDP uses the negotiated datagram length. Try `-l 1400`.
- `report_callback` receives cumulative bytes, elapsed time, direction, UDP sequence high-water mark, loss, reordering and jitter. Copy fields before returning. Successful result exchange sets `final`. The receiver tracks the latest 64 sequence numbers for duplicate and late datagrams.

## Quick Start

### 1. Start the iperf3 server on your PC

```bash
iperf3 -s
```

On Windows, allow the firewall ports first:

```cmd
netsh advfirewall firewall add rule name="iperf3 TCP" dir=in action=allow protocol=TCP localport=5201
netsh advfirewall firewall add rule name="iperf3 UDP" dir=in action=allow protocol=UDP localport=5201
```

### 2. Add to your CMakeLists.txt

```cmake
idf_component_register(
    ...
    REQUIRES otool_esp_iperf3_component
)
```

### 3. TCP client example

```c
#include "otool_iperf3.h"

void run_tcp_test(void)
{
    otool_iperf3_config_t cfg;
    otool_iperf3_get_default_config(&cfg, OTOOL_IPERF3_MODE_TCP_CLIENT);

    cfg.server_ip    = "192.168.1.100";
    cfg.duration_sec = 10;

    otool_iperf3_session_id_t session_id;
    ESP_ERROR_CHECK(otool_iperf3_start(&cfg, &session_id));

    while (otool_iperf3_is_running()) {
        vTaskDelay(pdMS_TO_TICKS(1000));
    }
}
```

### 4. UDP client example

```c
#include "otool_iperf3.h"

void run_udp_test(void)
{
    otool_iperf3_config_t cfg;
    otool_iperf3_get_default_config(&cfg, OTOOL_IPERF3_MODE_UDP_CLIENT);

    cfg.server_ip          = "192.168.1.100";
    cfg.duration_sec       = 10;
    cfg.target_bitrate_bps = 20 * 1000 * 1000;  /* 20 Mbps */

    otool_iperf3_session_id_t session_id;
    ESP_ERROR_CHECK(otool_iperf3_start(&cfg, &session_id));

    while (otool_iperf3_is_running()) {
        vTaskDelay(pdMS_TO_TICKS(1000));
    }
}
```

### 5. State callback

```c
static void on_iperf3_state(otool_iperf3_session_id_t session_id,
                             otool_iperf3_state_t state, void *user_ctx)
{
    ESP_LOGI("app", "iperf3 state: %s", otool_iperf3_state_to_string(state));
}

// In your config:
cfg.state_callback = on_iperf3_state;
cfg.user_ctx       = NULL;
```

---

## API Reference

### Types (`otool_iperf3_types.h`)

```c
typedef struct {
    otool_iperf3_mode_t  mode;               /* TCP/UDP client/server */
    const char          *server_ip;          /* Remote or local bind IPv4 */
    uint16_t             port;               /* default 5201 */
    uint32_t             duration_sec;       /* test duration */
    uint32_t             report_interval_sec;/* interval report period */
    uint32_t             buffer_len;         /* payload block size (0 = default) */
    int64_t              target_bitrate_bps; /* UDP: target rate; 0 = 1 Mbps default */
    int                  tos;               /* IP TOS/DSCP field */
    otool_iperf3_state_callback_t state_callback;
    void                *user_ctx;
    otool_iperf3_report_callback_t report_callback;
} otool_iperf3_config_t;
```

### Functions (`otool_iperf3.h`)

| Function | Description |
|----------|-------------|
| `otool_iperf3_get_default_config(cfg, mode)` | Fill `cfg` with safe defaults for the given mode |
| `otool_iperf3_validate_config(cfg)` | Validate config; returns error on invalid arguments |
| `otool_iperf3_start(cfg, &session_id)` | Start an asynchronous client or server and return its session ID |
| `otool_iperf3_stop(session_id)` | Request stop and wait for task to finish |
| `otool_iperf3_is_running()` | Returns `true` while the client or listener is active |
| `otool_iperf3_get_state()` | Returns current `otool_iperf3_state_t` |
| `otool_iperf3_mode_to_string(mode)` | Human-readable mode name |
| `otool_iperf3_state_to_string(state)` | Human-readable state name |

### States

| State | Meaning |
|-------|---------|
| `OTOOL_IPERF3_STATE_IDLE` | Not running |
| `OTOOL_IPERF3_STATE_STARTING` | Connecting or binding the listener |
| `OTOOL_IPERF3_STATE_RUNNING` | Connected client or listening server |
| `OTOOL_IPERF3_STATE_STOPPING` | Stop requested, draining |

---

## Kconfig Options

Access via `idf.py menuconfig` -> **OTOOL iperf3**

| Option | Default | Description |
|--------|---------|-------------|
| `CONFIG_OTOOL_IPERF3_ENABLE_TCP` | `y` | Enable TCP client mode |
| `CONFIG_OTOOL_IPERF3_ENABLE_UDP` | `y` | Enable UDP client mode |
| `CONFIG_OTOOL_IPERF3_DEFAULT_PORT` | `5201` | Default server port |
| `CONFIG_OTOOL_IPERF3_DEFAULT_DURATION_SEC` | `10` | Default test duration (s) |
| `CONFIG_OTOOL_IPERF3_DEFAULT_REPORT_INTERVAL_SEC` | `1` | Interval report period (s) |
| `CONFIG_OTOOL_IPERF3_DEFAULT_TCP_BUFFER_LEN` | `4096` | TCP block size (bytes) |
| `CONFIG_OTOOL_IPERF3_DEFAULT_UDP_BUFFER_LEN` | `1470` | UDP datagram payload (bytes) |

---

## Protocol Notes

This component implements the iperf3 control channel protocol:

```
Client                          Server
  |--- TCP connect (ctrl) ------->|
  |--- cookie (37 bytes) -------->|
  |<-- PARAM_EXCHANGE (9) --------|
  |--- JSON params --------------->|
  |<-- CREATE_STREAMS (10) -------|
  |--- TCP/UDP data connect ------>|   (TCP: same port, same cookie)
  |<-- TEST_START (1) ------------|
  |<-- TEST_RUNNING (2) ----------|
  |    ... send data ... -------->|
  |--- TEST_END (4) ------------->|
  |<-- EXCHANGE_RESULTS (13) -----|
  |--- client results (JSON) ---->|
  |<-- server results (JSON) -----|
  |<-- DISPLAY_RESULTS (14) ------|
  |--- IPERF_DONE (16) ---------->|
```

UDP data streams use a separate handshake on the same port:
- Client sends magic `0x36373839`; server replies `0x39383736`
- After handshake, client calls `connect()` so subsequent sends use `send()` not `sendto()`

---

## Examples

See [`examples/basic_client/`](examples/basic_client/) for a complete standalone example with WiFi initialization.

---

## Limitations / Not Yet Implemented

- IPv6
- JSON output (`--json`)
- OpenSSL / authentication
- SCTP
- Console command integration
- Multiple parallel streams (`-P N`)

---

## License

MIT — see [LICENSE](LICENSE)

Copyright (c) 2024-2025 onexs-xsi
