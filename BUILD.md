# Build Instructions & check_abi.sh Expected Output

## Prerequisites
- Linux/macOS build host (or WSL2 on Windows)
- Android NDK r26+ installed, `ANDROID_NDK` env var set
- CMake 3.18+
- Zygisk Next headers (`zygisk.hpp`) — available from Zygisk Next source

## Run check_abi.sh on Target Device
```sh
adb push gles_wallhack/check_abi.sh /data/local/tmp/
adb shell sh /data/local/tmp/check_abi.sh
```

### Expected Output (typical for com.dts.freefiremax on Dimensity 8500-Ultra)
```
=== Processes matching 'com.dts.freefiremax' ===
  12345 com.dts.freefiremax com.dts.freefiremax
  12346 com.dts.freefiremax:push com.dts.freefiremax:push

=== ABI properties ===
[ro.product.cpu.abi]: [arm64-v8a]
[ro.product.cpu.abi2]: [armeabi-v7a]
[ro.product.cpu.abilist]: [arm64-v8a,armeabi-v7a]

=== Per-process maps inspection ===
--- pid 12345 ---
  [maps] libunity/libil2cpp present
  [check] read /proc/12345/maps and /proc/12345/status manually to confirm arm64 vs arm

=== Conclusion ===
Build and ship both arm64-v8a and armeabi-v7a. The loader selects by
args->is_64_bit at runtime in postAppSpecialize.
```

**Note**: Free Fire Max on modern MediaTek devices runs as **64-bit (arm64-v8a)**. The 32-bit ABI is kept for compatibility with older devices/emulators. The loader selects by `args->is_64_bit` at runtime.

## Build Both ABIs

```sh
cd gles_wallhack/jni

# arm64-v8a
mkdir -p build-arm64 && cd build-arm64
cmake -DANDROID_ABI=arm64-v8a -DCMAKE_BUILD_TYPE=Release ..
cmake --build . --config Release -j$(nproc)
cd ..

# armeabi-v7a
mkdir -p build-armv7 && cd build-armv7
cmake -DANDROID_ABI=armeabi-v7a -DCMAKE_BUILD_TYPE=Release ..
cmake --build . --config Release -j$(nproc)
cd ..

# Copy to module zygisk/ directory
cp build-arm64/zygisk/arm64-v8a.so ../zygisk/arm64-v8a.so
cp build-armv7/zygisk/armeabi-v7a.so ../zygisk/armeabi-v7a.so
```

### Expected .so Sizes (stripped, -O2, c++_static)
| ABI | Approximate Size |
|-----|------------------|
| arm64-v8a | ~180-220 KB |
| armeabi-v7a | ~160-200 KB |

## Package Module Zip
```sh
cd gles_wallhack
zip -r gles_wallhack-v1.0.0.zip . -x "jni/build*" "*.log"
```

## Install
```sh
# Via KernelSU Manager: flash the zip
# Or via ksud:
ksud module install gles_wallhack-v1.0.0.zip
ksud module enable gles_wallhack
reboot
```

## Troubleshooting Build
- **zygisk.hpp not found**: Clone Zygisk Next, point `ZYGISK_INCLUDE_DIR` to its `include/` dir, or install headers to NDK sysroot.
- **Linker errors**: Ensure `libEGL.so` and `libGLESv2.so` are in NDK sysroot (they are).
- **Missing symbols**: The payload resolves GL entry points at runtime via `dlopen`/`dlsym`; NDK only needs headers.
- **C++ exceptions/RTTI**: Disabled via `-fno-exceptions -fno-rtti` as required.
