# iec61850-bridge

`iec61850d` is a small daemon that speaks IEC 61850 MMS to IEDs (built on [libIEC61850](https://github.com/mz-automation/libiec61850)) and exposes the **IEC 61850-7-2 ACSI services** as JSON-RPC 2.0 over a local socket.

The [Summitronics IEC 61850 Android app](https://github.com/Summitronics/iec61850-android) starts `iec61850d` as a separate process and talks to it only through that socket. The app never links to libIEC61850.

## License

This program is free software under the **GNU General Public License, version 3**. See [`LICENSE`](LICENSE). The vendored dependencies keep their own licenses; see the [`thirdparty`](https://github.com/Summitronics/thirdparty) repo.

This repo will be made public before the app's first external release. It must only ever contain material that can be published: no secrets, no customer ICD/SCD files, and nothing proprietary from any employer or vendor.

## Layout

| Path | Contents |
| :--- | :--- |
| `third_party/` | Submodule: [`thirdparty`](https://github.com/Summitronics/thirdparty) (libIEC61850 1.6.3, Mbed TLS 3.6, cJSON) |
| `src/` | The daemon (C11), and the demo IED in `src/demo/` |
| `demo/` | The demo IED's sample substation: [`substation.scd`](demo/substation.scd) and the model generated from it |
| `docs/` | [Architecture](docs/architecture.md) (process, threads, source files, adding a method) and [building](docs/building.md) in depth |
| `protocol/` | Protocol 1.1.0: [specification](protocol/README.md) and [OpenRPC / JSON Schema document](protocol/iec61850d.openrpc.json) |
| `cmake/` | Builds libIEC61850 from a prepared copy of the submodule with the pinned Mbed TLS; derives the build version from git |
| `VERSION`, `CHANGELOG.md` | Last released version and the change log ([versioning](#versioning-and-releases)) |
| `tests/` | Integration tests (Python standard library only) and a protocol-document consistency check |
| `tools/ied-sim/` | IED simulator: libIEC61850's example servers in a Docker image, plus a throwaway test PKI generator |

## Building

Requires CMake 3.22+, Ninja and a C compiler; Android builds need the NDK (`ANDROID_NDK_HOME`). Fetch the submodules first:

```sh
git submodule update --init --recursive
cmake --preset host && cmake --build build/host                  # build/host/iec61850d, iec61850-demo-ied
cmake --preset host-debug && cmake --build build/host-debug      # ASan + UBSan
cmake --preset android-arm64-v8a && cmake --build build/android-arm64-v8a
```

The Android presets (`android-arm64-v8a`, `android-armeabi-v7a`, `android-x86_64`, API 29) produce PIE executables named `libiec61850d.so` and `libiec61850-demo-ied.so`. The app ships it in `jniLibs/<abi>/` so the installer extracts it to the native library directory, the one place an app may execute files from, and starts it from there. [Building](docs/building.md) explains the presets, how libIEC61850 is built and the Android specifics.

## Running

```sh
echo "$TOKEN" | build/host/iec61850d --socket /tmp/iec61850d.sock   # prints READY, exits when stdin closes
```

See the [protocol specification](protocol/README.md) for the handshake, methods, notifications and error codes.

### GOOSE capture

`iec61850d --capture-goose IFACE` writes every GOOSE frame seen on `IFACE` (Ethertype 0x88B8, with or without an 802.1Q tag, which is put back if the kernel took it off) to stdout as a pcap stream with nanosecond timestamps, until stdin closes. It joins all multicast on the interface and needs `CAP_NET_RAW`, so on Android it only runs through `su` on a rooted device. Decoding is the client's job; any pcap reader can read the stream:

```sh
(sleep 10) | sudo build/host/iec61850d --capture-goose eth0 > goose.pcap   # exit status 3 without root
```

`iec61850-goose-pub IFACE` (Linux hosts only) publishes a fixed sequence of eight GOOSE messages with libIEC61850 for the capture tests. [`tools/goose-pub/goose-pub.pcap`](tools/goose-pub/goose-pub.pcap) is that sequence captured on `lo`, and [`goose-pub.scd`](tools/goose-pub/goose-pub.scd) describes the publisher; clients use them as sample data.

### Demo IED

`iec61850-demo-ied` is a simulated IED for demos, first runs and app review, where no real IED is reachable. It serves the 11 kV feeder bay in [`demo/substation.scd`](demo/substation.scd) on `127.0.0.1:10102` until stdin closes:

```sh
build/host/iec61850-demo-ied --port 10102     # prints READY; --bind 0.0.0.0 to reach it from elsewhere
build/host/iec61850-demo-ied --files /tmp/demo-files   # also serves files from that directory
```

| Logical device | Contents |
| :--- | :--- |
| `DemoCtrl` | Circuit breaker `XCBR1` operated through `CSWI1.Pos` (select before operate), busbar disconnector `XSWI1` through `CSWI2.Pos` (direct, enhanced security), lamp test `GGIO1.SPCSO1`. Interlocking: the disconnector only moves with the breaker open, and the breaker waits while the disconnector moves; `CILO1` and `CILO2` publish this as `EnaOpn` and `EnaCls`. Data set `Positions` with reports `PositionsRCB` and `PositionsBRCB`. |
| `DemoMeas` | `MMXU1`: a varying load around 6.5 MW, frequency, phase currents and voltages. They drop to zero when the breaker or disconnector opens. Data set `Measurements` with an integrity report every 2 s. |
| `DemoProt` | Definite-time overcurrent `PTOC1`: start above `StrVal` (800 A, writable, FC SP), trip `PTRC1.Tr` after `OpDlTmms` (300 ms), which opens the breaker. High-set stage `PTOC2` with its settings in two setting groups (`LLN0.SGCB`): group 1 normal (1500 A, 100 ms), group 2 maintenance (600 A, instantaneous), editable with SGEdit. Data set `Trips` with report `TripsRCB`. |

With `--files DIR`, the demo IED serves `DIR` through the MMS file services: a sample COMTRADE (1999, ASCII) fault record in `COMTRADE/` on first start, a new record after every protection trip, and `LOG/events.log` with switch operations, trips and setting group changes. Clients may also upload and delete files there. Without it, file services are off.

The executable embeds `demo/substation.cfg`. After changing the SCD, run [`demo/gen-config.sh`](demo/gen-config.sh) (needs Java) and commit both files.

## Testing

The tests start the daemon and the demo IED themselves, and need the simulator, which listens on ports 10102–10106 and 3782 (TLS):

```sh
docker build -f tools/ied-sim/Dockerfile -t iec61850-ied-sim .
tools/ied-sim/gen-test-pki.sh build/test-pki
docker run -d --rm --name ied-sim -p 127.0.0.1:10102-10106:10102-10106 -p 127.0.0.1:3782:3782 \
  -v "$PWD/build/test-pki:/opt/ied-sim/tls:ro" iec61850-ied-sim
python3 -m unittest discover -s tests -v
IEC61850D_BIN=build/host-debug/iec61850d IEC61850_DEMO_IED_BIN=build/host-debug/iec61850-demo-ied \
  python3 -m unittest discover -s tests -v
```

The GOOSE capture tests run only as root, on the loopback interface; otherwise they are skipped.

To test an Android build, push it to a device or emulator and set `IEC61850D_ADB_SERIAL`; see the header of [`tests/test_integration.py`](tests/test_integration.py).

CI ([`.github/workflows/ci.yml`](.github/workflows/ci.yml)) runs on the self-hosted `homelab` runner when it is online, and otherwise on a GitHub-hosted runner, which installs the NDK and emulator itself and skips the emulator tests without KVM. Its first job checks the runner with the repository secret `RUNNER_STATUS_TOKEN`; run it by hand with **Run workflow** to choose `homelab` or `github`.

## Versioning and releases

Two things carry a [Semantic Versioning 2.0.0](https://semver.org/spec/v2.0.0.html) number:

- **The daemon**, in [`VERSION`](VERSION). Its public API is the command line, the socket and stdin contract, and the protocol it speaks. `VERSION` holds the last released version (`0.0.0` until the first release) and changes only in a release commit.
- **The protocol**, `IEC61850D_PROTOCOL_VERSION` in `CMakeLists.txt` and `info.version` in the OpenRPC document. It changes in the commit that changes the protocol ([rules](protocol/README.md#versioning)). A protocol MAJOR change makes the next daemon release a MAJOR release (MINOR while the daemon is at 0.y.z).

| Change since the last release | Daemon bump (from 1.0.0) | Daemon bump (0.y.z) |
| :--- | :--- | :--- |
| Incompatible: removed or changed option, method or field, protocol MAJOR | MAJOR | MINOR |
| Compatible addition: new option, method, field, protocol MINOR | MINOR | PATCH |
| Fixes only | PATCH | PATCH |

Commits add their notable changes under `[Unreleased]` in [`CHANGELOG.md`](CHANGELOG.md) and never touch `VERSION`.

`iec61850d --version` and `protocol.hello` report the exact build. A build of a release tag reports that version. Any other commit reports a pre-release that sorts between two releases, such as `0.1.1-dev.4+g1a2b3c4` (four commits after `v0.1.0`), with `.dirty` added for uncommitted changes.

To release, check that CI is green on `main`, then:
1. Make a commit named `Release x.y.z` that sets `VERSION` and turns `[Unreleased]` into `## [x.y.z] - YYYY-MM-DD`.
2. Push a signed annotated tag, `git tag -s vx.y.z -m x.y.z`.

[`release.yml`](.github/workflows/release.yml) then checks the tag against `VERSION`, the changelog and `main`, and runs the full CI on the tagged commit. It publishes a GitHub Release with the Linux and Android binaries, a complete source tarball that includes the submodules, and `SHA256SUMS`. Pre-releases (`-alpha.N`, `-beta.N`, `-rc.N`) are marked as such. Published tags are never moved; a broken release is fixed by the next patch. It builds all presets, runs the suite against the simulator with the release and sanitizer builds and with the x86_64 build in an Android emulator, and uploads the binaries.
