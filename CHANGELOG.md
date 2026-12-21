# Changelog

All notable changes to `iec61850d` are documented here. The format follows [Keep a Changelog 1.1.0](https://keepachangelog.com/en/1.1.0/), and the project is versioned with [Semantic Versioning 2.0.0](https://semver.org/spec/v2.0.0.html) as described in the [README](README.md#versioning-and-releases). Protocol version changes are listed here too.

## [Unreleased]

## [0.1.1] - 2026-12-21

### Added

- Protocol 1.1.0: `associate` takes an optional `network` on Android, an Android network handle, and connects over that network, so an IED on a USB Ethernet adapter's subnet is reached while Wi-Fi is the default network. `protocol.hello` lists the `network` feature where it is supported.
- `iec61850d --capture-goose IFACE` writes the GOOSE frames seen on a network interface to stdout as a pcap stream until stdin closes. It needs root, so on Android it runs through `su` on rooted devices. `iec61850-goose-pub`, a GOOSE publisher for testing it, is built on Linux hosts.
- `iec61850-demo-ied`, a simulated 11 kV feeder bay IED built from the sample substation in `demo/substation.scd`: circuit breaker and disconnector controls with interlocking published by `CILO` nodes, live measurements, an overcurrent protection that trips the breaker with a high-set stage in two setting groups, reports, and with `--files` a file service holding COMTRADE fault records and an event log. It is built for Linux and Android like `iec61850d`.

## [0.1.0] - 2026-12-20

### Added

- `iec61850d`, a daemon serving the IEC 61850-7-2 ACSI services as JSON-RPC 2.0 over a framed Unix socket. It covers association, model browsing, data, data sets, reporting, control, setting groups and files, over TCP or TLS, with optional ACSE password authentication.
- Protocol 1.0.0: the specification, plus an OpenRPC document with JSON Schema, in `protocol/`.
- Builds for Linux and for Android `arm64-v8a`, `armeabi-v7a` and `x86_64` (API 29 and later), against [thirdparty 0.1.0](https://github.com/Summitronics/thirdparty/releases/tag/v0.1.0): libIEC61850 1.6.3, Mbed TLS 3.6.8 and cJSON 1.7.19.
- An IED simulator (`tools/ied-sim`), integration tests, and CI on the homelab runner.
- Build versions derived from git (`0.0.1-dev.N+g<sha>` between releases), and a release workflow.

[Unreleased]: https://github.com/Summitronics/iec61850-bridge/compare/v0.1.1...HEAD
[0.1.1]: https://github.com/Summitronics/iec61850-bridge/compare/v0.1.0...v0.1.1
[0.1.0]: https://github.com/Summitronics/iec61850-bridge/releases/tag/v0.1.0
