# otool_esp_iperf3_component

[![License: MIT](https://img.shields.io/badge/License-MIT-yellow.svg)](LICENSE)
[![ESP-IDF](https://img.shields.io/badge/ESP--IDF-%3E%3D5.5.3-blue)](https://docs.espressif.com/projects/esp-idf/en/stable/)

**语言 / Language：** 中文（当前）｜ [English](README_EN.md)

---

适用于 ESP32 系列 SoC 的 ESP-IDF **iperf3 客户端和服务端协议**组件。
通过 WiFi（或任何 TCP/IP 接口）向 PC 端 `iperf3 -s` 服务器发起吞吐量测试。

---

## 功能特性

- **TCP 客户端** — 不限速发送，可配置发送块大小
- **UDP 客户端** — 精确码率控制（pacing），可配置目标带宽
- **兼容标准 iperf3 协议** — 控制通道握手、JSON 参数交换、结果交换
- **异步任务** — 基于 FreeRTOS 任务的异步启动和停止请求
- **状态回调** — STARTING / RUNNING / IDLE 状态变化通知
- **周期报告** — 可配置间隔的吞吐量日志输出
- **汇总报告** — 测试结束后输出总传输量、码率、丢包率
- **Kconfig 可配置** — 端口、时长、缓冲区大小等均可通过 menuconfig 调整

## 环境要求

- ESP-IDF **>= 5.5.3**
- 具备 WiFi 的 ESP32 系列 SoC（已验证：ESP32-P4 + ESP32-C6 via esp-hosted、ESP32-S3）
- 网络可达的 PC，运行 `iperf3 -s`

## 安装方式

### git submodule

```bash
git submodule add <repo-url> components/otool_esp_iperf3_component
git submodule update --init --recursive
```

### 本地组件

将仓库复制或克隆至项目的 `components/` 目录下。

### idf_component.yml 依赖声明

```yaml
dependencies:
  otool_esp_iperf3_component:
    path: components/otool_esp_iperf3_component
```

## 服务端

取得本地 IPv4 后调用下例。组件会复制地址。服务端与客户端共用一个任务名额，监听期间可依次接收多次测试。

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

- `OTOOL_IPERF3_MODE_SERVER` 同时支持 TCP 和 UDP。选择 `OTOOL_IPERF3_MODE_TCP_SERVER` 或 `OTOOL_IPERF3_MODE_UDP_SERVER` 可限制数据协议。控制连接始终使用 TCP。传入空地址指针会绑定所有本地 IPv4 地址。服务无鉴权，仅在可信网络使用。
- 启动成功表示任务已创建。等待 `RUNNING` 再连接。绑定失败会回到 `IDLE`。网络断开时调用 `otool_iperf3_request_stop(id)`，进入 `IDLE` 后用新地址启动。需要同步等待时，在回调之外调用 `otool_iperf3_stop(id)`。
- 默认端口 5201。支持单流计时测试（1 至 300 秒）、反向 `-R` 和 UDP 64 位序号。暂不支持 `--bidir`、`-O`、`-n`、`-k` 或并行流。TCP 分块上限 16 KiB。UDP 按协商的报文长度分配内存，建议 `-l 1400`。
- `report_callback` 收到服务端累计字节、用时、方向、UDP 序号上界、丢包、乱序和抖动。成功交换结果后 `final` 为真。回调返回前复制所需字段。接收端对最近 64 个 UDP 序号去重并修正迟到报文。

## 快速上手

### 1. 在 PC 上启动 iperf3 服务端

```bash
iperf3 -s
```

Windows 系统需以管理员身份先放行防火墙端口：

```cmd
netsh advfirewall firewall add rule name="iperf3 TCP" dir=in action=allow protocol=TCP localport=5201
netsh advfirewall firewall add rule name="iperf3 UDP" dir=in action=allow protocol=UDP localport=5201
```

### 2. 在 CMakeLists.txt 中声明依赖

```cmake
idf_component_register(
    ...
    REQUIRES otool_esp_iperf3_component
)
```

### 3. TCP 客户端示例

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

### 4. UDP 客户端示例

```c
#include "otool_iperf3.h"

void run_udp_test(void)
{
    otool_iperf3_config_t cfg;
    otool_iperf3_get_default_config(&cfg, OTOOL_IPERF3_MODE_UDP_CLIENT);

    cfg.server_ip          = "192.168.1.100";
    cfg.duration_sec       = 10;
    cfg.target_bitrate_bps = 20 * 1000 * 1000;  /* 目标码率 20 Mbps */

    otool_iperf3_session_id_t session_id;
    ESP_ERROR_CHECK(otool_iperf3_start(&cfg, &session_id));

    while (otool_iperf3_is_running()) {
        vTaskDelay(pdMS_TO_TICKS(1000));
    }
}
```

### 5. 状态回调

```c
static void on_iperf3_state(otool_iperf3_session_id_t session_id,
                             otool_iperf3_state_t state, void *user_ctx)
{
    ESP_LOGI("app", "iperf3 状态: %s", otool_iperf3_state_to_string(state));
}

/* 配置时挂载回调 */
cfg.state_callback = on_iperf3_state;
cfg.user_ctx       = NULL;
```

---

## API 参考

### 配置结构体（`otool_iperf3_types.h`）

```c
typedef struct {
    otool_iperf3_mode_t  mode;               /* 模式：TCP/UDP 客户端/服务端 */
    const char          *server_ip;          /* 客户端目标或服务端本地 IPv4 */
    uint16_t             port;               /* 端口，默认 5201 */
    uint32_t             duration_sec;       /* 测试时长（秒） */
    uint32_t             report_interval_sec;/* 周期报告间隔（秒） */
    uint32_t             buffer_len;         /* 发送块大小（字节），0 = 使用默认值 */
    int64_t              target_bitrate_bps; /* UDP 目标码率（bps），0 = 默认 1 Mbps */
    int                  tos;               /* IP TOS/DSCP 字段 */
    otool_iperf3_state_callback_t state_callback; /* 状态变化回调，可为 NULL */
    void                *user_ctx;           /* 传给回调的用户指针 */
    otool_iperf3_report_callback_t report_callback;
} otool_iperf3_config_t;
```

### 函数列表（`otool_iperf3.h`）

| 函数 | 说明 |
|------|------|
| `otool_iperf3_get_default_config(cfg, mode)` | 按模式填充安全默认值 |
| `otool_iperf3_validate_config(cfg)` | 校验配置，参数非法时返回 `ESP_ERR_INVALID_ARG` |
| `otool_iperf3_start(cfg, &session_id)` | 启动异步客户端或服务端任务，返回会话 ID |
| `otool_iperf3_stop(session_id)` | 请求停止并等待任务退出 |
| `otool_iperf3_is_running()` | 客户端或监听服务存活时返回 `true` |
| `otool_iperf3_get_state()` | 返回当前 `otool_iperf3_state_t` |
| `otool_iperf3_mode_to_string(mode)` | 模式枚举转可读字符串 |
| `otool_iperf3_state_to_string(state)` | 状态枚举转可读字符串 |

### 状态说明

| 状态 | 含义 |
|------|------|
| `OTOOL_IPERF3_STATE_IDLE` | 未运行 |
| `OTOOL_IPERF3_STATE_STARTING` | 正在连接或绑定端口 |
| `OTOOL_IPERF3_STATE_RUNNING` | 客户端已连接或服务端正在监听 |
| `OTOOL_IPERF3_STATE_STOPPING` | 已请求停止，等待任务退出 |

---

## Kconfig 配置项

执行 `idf.py menuconfig` → **OTOOL iperf3**

| 配置项 | 默认值 | 说明 |
|--------|--------|------|
| `CONFIG_OTOOL_IPERF3_ENABLE_TCP` | `y` | 启用 TCP 客户端模式 |
| `CONFIG_OTOOL_IPERF3_ENABLE_UDP` | `y` | 启用 UDP 客户端模式 |
| `CONFIG_OTOOL_IPERF3_DEFAULT_PORT` | `5201` | 默认服务器端口 |
| `CONFIG_OTOOL_IPERF3_DEFAULT_DURATION_SEC` | `10` | 默认测试时长（秒） |
| `CONFIG_OTOOL_IPERF3_DEFAULT_REPORT_INTERVAL_SEC` | `1` | 周期报告间隔（秒） |
| `CONFIG_OTOOL_IPERF3_DEFAULT_TCP_BUFFER_LEN` | `4096` | TCP 发送块大小（字节） |
| `CONFIG_OTOOL_IPERF3_DEFAULT_UDP_BUFFER_LEN` | `1470` | UDP 数据报载荷大小（字节） |

---

## 协议说明

本组件实现了标准 iperf3 控制通道协议：

```
客户端                          服务端
  |--- TCP 连接（控制通道）------->|
  |--- cookie（37 字节）---------->|
  |<-- PARAM_EXCHANGE (9) --------|  服务端请求参数
  |--- JSON 参数 ----------------->|  发送测试配置
  |<-- CREATE_STREAMS (10) -------|  服务端请求建立数据流
  |--- TCP/UDP 数据连接 ---------->|  （TCP：同端口发送相同 cookie）
  |<-- TEST_START (1) ------------|
  |<-- TEST_RUNNING (2) ----------|
  |    ... 持续发送数据 ---------->|
  |--- TEST_END (4) ------------->|  客户端主动结束
  |<-- EXCHANGE_RESULTS (13) -----|
  |--- 客户端结果（JSON）-------->|
  |<-- 服务端结果（JSON）---------|
  |<-- DISPLAY_RESULTS (14) ------|
  |--- IPERF_DONE (16) ---------->|  客户端发送，服务端退出循环
```

**UDP 数据流握手**（与控制通道同端口）：
- 客户端发送魔数 `0x36373839`，服务端回复 `0x39383736`
- 握手成功后客户端调用 `connect()`，后续使用 `send()` 而非 `sendto()`

---

## 示例工程

完整的独立示例（含 WiFi 初始化）请参见 [`examples/basic_client/`](examples/basic_client/)。

---

## 未实现功能

- IPv6 支持
- JSON 格式输出（`--json`）
- OpenSSL / 鉴权
- SCTP
- 控制台命令集成
- 多并发流（`-P N`）

---

## 许可证

MIT — 详见 [LICENSE](LICENSE)

Copyright (c) 2024-2025 onexs-xsi
