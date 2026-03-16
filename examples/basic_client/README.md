# Basic Client Example

Demonstrates using `otool_esp_iperf3_component` to run an iperf3 TCP or UDP throughput test against a PC iperf3 server.

## Hardware Required

Any ESP-IDF-supported target with WiFi (ESP32, ESP32-S3, ESP32-C6, etc.)

## Prerequisites

Install iperf3 on the PC and start the server:

```bash
# Linux / macOS
iperf3 -s

# Windows (download from https://iperf.fr/iperf-download.php)
.\iperf3.exe -s
```

On Windows, allow the ports through the firewall:

```cmd
netsh advfirewall firewall add rule name="iperf3 TCP" dir=in action=allow protocol=TCP localport=5201
netsh advfirewall firewall add rule name="iperf3 UDP" dir=in action=allow protocol=UDP localport=5201
```

## Configuration

Edit the macros at the top of `main/basic_client_example.c`, or use `idf.py menuconfig` if you add a Kconfig entry:

| Macro | Default | Description |
|-------|---------|-------------|
| `EXAMPLE_WIFI_SSID` | `"your_ssid"` | WiFi network name |
| `EXAMPLE_WIFI_PASSWORD` | `"your_password"` | WiFi password |
| `EXAMPLE_IPERF3_SERVER_IP` | `"192.168.1.100"` | iperf3 server IP |
| `EXAMPLE_IPERF3_MODE` | `0` | `0` = TCP, `1` = UDP |
| `EXAMPLE_IPERF3_UDP_BITRATE_BPS` | `10000000` | UDP target bitrate (bps) |
| `EXAMPLE_IPERF3_DURATION_SEC` | `10` | Test duration (seconds) |

## Build and Flash

```bash
idf.py -DEXTRA_COMPONENT_DIRS=../.. build flash monitor
```

## Expected Output

```
I (xxx) iperf3_example: Got IP: 192.168.1.107
I (xxx) iperf3_example: Starting iperf3 TCP client -> 192.168.1.100:5201, duration=10s
I (xxx) iperf3_cli: State: PARAM_EXCHANGE
I (xxx) iperf3_cli: State: CREATE_STREAMS
I (xxx) iperf3_cli: State: TEST_RUNNING
I (xxx) iperf3_cli: TCP client sending, blksize=16384, duration=10 sec
I (xxx) iperf3_cli: [  0.0-  1.0 sec]  xxxxxxx Bytes  xx.x Mbits/sec
...
I (xxx) iperf3_cli: iperf3 Done.
I (xxx) iperf3_example: iperf3 test complete.
```
