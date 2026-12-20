# Building

The [README](../README.md#building) has the quick start. This page explains what the build does and how to work on it.

## Requirements

- CMake 3.22 or later, Ninja, and a C11 compiler (GCC or Clang) for host builds.
- The Android NDK for Android builds, with `ANDROID_NDK_HOME` pointing at it. NDK r28 and later link 64-bit executables with 16 KB page alignment by default, which Google Play requires.
- Java 8 or later only to regenerate the demo IED's model.
- Docker and Python 3 for the tests.

## Presets

| Preset | Output | Notes |
| :--- | :--- | :--- |
| `host` | `build/host/iec61850d`, `iec61850-demo-ied` | Release build for the machine you're on |
| `host-debug` | `build/host-debug/…` | Debug build with AddressSanitizer and UndefinedBehaviorSanitizer |
| `android-arm64-v8a`, `android-armeabi-v7a`, `android-x86_64` | `build/android-<abi>/libiec61850d.so`, `libiec61850-demo-ied.so` | API 29, PIE executables |

Every preset builds in `build/<preset>/` with Ninja, so presets never share a build tree.

## How libIEC61850 is built

[`cmake/Libiec61850.cmake`](../cmake/Libiec61850.cmake) builds libIEC61850 and Mbed TLS from the [`thirdparty`](https://github.com/Summitronics/thirdparty) submodule without changing it:

1. At configure time it runs thirdparty's `scripts/prepare.sh`, which copies libIEC61850 into the build tree and applies thirdparty's patches.
2. It links the pinned Mbed TLS into that copy at the path libIEC61850 expects, so Mbed TLS is compiled with libIEC61850's own flags.
3. It re-copies only when the pinned commit or the patches change, so rebuilds stay incremental.

To try a libIEC61850 change, make it in thirdparty (as a patch, following its README), point the submodule at that commit, and configure again.

## Android specifics

- **Executables named like libraries.** With `IEC61850D_ANDROID_LIBNAME`, the outputs are named `lib*.so` so an APK can carry them in `jniLibs/<abi>/`. Android extracts them to the app's native library directory, the only place an app may execute files from. They are still executables, not shared libraries.
- **No `libpthread` or `librt`.** libIEC61850 links both on every Unix; bionic has them in libc and the NDK ships neither, so the build gives the linker empty stand-ins.
- **16 KB pages.** The Android app's build checks that every 64-bit executable has its LOAD segments aligned to 16 KB and fails otherwise. To check by hand:

  ```sh
  "$ANDROID_NDK_HOME"/toolchains/llvm/prebuilt/linux-x86_64/bin/llvm-readelf -lW build/android-arm64-v8a/libiec61850d.so | grep LOAD
  ```

  The last column, the alignment, must be `0x4000` or larger.

## Version

[`cmake/Version.cmake`](../cmake/Version.cmake) derives the version a build reports from [`VERSION`](../VERSION) and git: the release version on its tag, and a dev pre-release such as `0.1.1-dev.4+g1a2b3c4` anywhere else, with `.dirty` for uncommitted changes. A source tarball without git reports `VERSION` as is. See [versioning and releases](../README.md#versioning-and-releases).

## The demo IED's model

The demo IED embeds [`demo/substation.cfg`](../demo/substation.cfg), generated from [`demo/substation.scd`](../demo/substation.scd) by libIEC61850's `genconfig`. After changing the SCD, run [`demo/gen-config.sh`](../demo/gen-config.sh) and commit both files; the build never runs Java.

## Troubleshooting

- **`ANDROID_NDK_HOME` is not set**: the Android presets read the toolchain file from it.
- **Mbed TLS or libIEC61850 sources are missing**: run `git submodule update --init --recursive`.
- **A sanitizer reports a leak or overflow in a test**: reproduce with the `host-debug` binaries, as in the README's testing section.
