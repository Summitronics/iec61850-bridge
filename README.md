# iec61850-bridge

`iec61850d` is a small daemon that speaks IEC 61850 MMS to IEDs (built on [libIEC61850](https://github.com/mz-automation/libiec61850)) and exposes the **IEC 61850-7-2 ACSI services** as JSON-RPC 2.0 over a local socket.

The [Summitronics IEC 61850 Android app](https://github.com/Summitronics/iec61850-android) starts `iec61850d` as a separate process and talks to it only through that socket. The app never links to libIEC61850.

## License

This program is free software under the **GNU General Public License, version 3**. See [`LICENSE`](LICENSE). The vendored dependencies keep their own licenses; see the [`thirdparty`](https://github.com/Summitronics/thirdparty) repo.

This repo will be made public before the app's first external release. It must only ever contain material that can be published: no secrets, no customer ICD/SCD files, and nothing proprietary from any employer or vendor.

## Layout (planned)

| Path | Contents |
| :--- | :--- |
| `third_party/` | Submodule: [`thirdparty`](https://github.com/Summitronics/thirdparty) (libIEC61850, mbedTLS, cJSON) |
| `src/` | The daemon |
| `protocol/` | Protocol specification and JSON Schema — draft in [`protocol/README.md`](protocol/README.md) |
| `cmake/` | Android NDK and host toolchains |
| `tools/ied-sim/` | Docker IED simulator built from libIEC61850's example servers, used in CI |

Builds will target `arm64-v8a`, `armeabi-v7a`, `x86_64` and a Linux host build.
