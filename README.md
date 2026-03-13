# otool_esp_iperf3_component

This component is the project-local iperf3 client implementation for ESP-IDF.

Current scope:

- IPv4 TCP client
- IPv4 UDP client
- async task-based start/stop flow
- control channel handshake and parameter exchange
- interval and summary log output
- configuration validation

Current policy:

- `example/iperf` may be used only as behavior reference
- no source file is copied or directly imported from `example/iperf`

Not implemented yet:

- iperf3 server mode
- JSON output
- OpenSSL authentication
- SCTP
- console commands
- iperf2 compatibility shim
- hardware interoperability validation

Current status:

- component builds successfully on ESP-IDF v5.5.3
- runtime client path is implemented in local source files under `src/`
- no file from `example/iperf` participates in component compilation
- protocol compatibility still needs device-side interoperability testing with a PC iperf3 server