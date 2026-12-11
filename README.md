# GLES Wallhack — KernelSU + Zygisk Next Module

OpenGL ES wallhack for `com.dts.freefiremax` (package == process). Works on
Android 15/16, HyperOS, MediaTek Dimensity 8500-Ultra, Mali-G720 MC8. Built for
both `arm64-v8a` and `armeabi-v7a`; the loader selects by process bitness at
runtime.

## Prerequisites

- KernelSU-Next installed and active
- Zygisk Next enabled in KernelSU settings
- The target process is `com.dts.freefiremax`
- Graphics API: OpenGL ES 2 / 3

## Installation

### Via KernelSU Manager

1. Flash the module zip through the KernelSU Manager app (or copy the module
   folder to `/data/adb/modules/gles_wallhack`).
2. Reboot.
3. Verify Zygisk Next is enabled: KernelSU settings → Zygisk Next → ON.
4. Launch `com.dts.freefiremax`. The module loads in `postAppSpecialize`,
   before `JNI_OnLoad` and before Unity's GL init.

### Via `ksud` (command line)

```sh
ksud module install /path/to/gles_wallhack.zip
# or, from an extracted folder:
ksud module install /data/adb/modules/gles_wallhack
ksud module enable gles_wallhack
reboot
```

No `magisk` binaries, no `resetprop`, and no `magisk --sqlite` are used.

## Configuration

Edit `MODPATH/config.txt` (or `/data/adb/modules/gles_wallhack/config.txt`):

| Key   | Values | Meaning |
|-------|--------|---------|
| enabled | 0\|1 | Master switch. 0 = module loads but all hooks pass through. |
| mode | range\|always | `range` = `glDepthRange(0,0)` (default, safer). `always` = `glDepthFunc(GL_ALWAYS)`. |
| replay | 0\|1 | `0` = off (default). `1` = drain captured draws at `eglSwapBuffers`. |
| learn | 0\|1 | `1` = write each distinct `{count,type,stride,shader_hash}` tuple once to `MODDIR/log/draws-<pid>.csv` (cap 4096 lines). |
| debug | 0\|1 | `0` = quiet (default). `1` = verbose logcat + `run.log`. |

A comment per key lists valid values. Changes take effect on next app launch.

## Signature Database

`signatures.txt` holds one target per line, `#` comments, `key=value` fields:

- `shader_hash=` — FNV-1a over the source passed to `glShaderSource`, truncated to 16 hex chars.
- `index_count=` — expected index count; matched as a band ± `tolerance` (default 32).
- `tolerance=` — index_count band (default 32).
- `stride=` — vertex stride in bytes.
- `mode=` — `range` or `always`, overrides config.txt for this signature.
- `enabled=` — `0\|1`, per-signature enable.

All populated fields must match; any subset may be populated.

The primary anchor for this title is `shader_hash` on shader variants whose
source declares bone matrices / skinning uniforms, plus a stride that includes
bone weights. Skins change textures, not geometry, so these stay stable across
cosmetics.

### Learn-mode workflow

1. Set `learn=1`, `debug=1`, `enabled=1` in `config.txt`.
2. Launch the game and play in Training Grounds across several LOD distances.
3. Pull `MODDIR/log/draws-<pid>.csv` and inspect the tuples.
4. Choose tuples that correspond to player-character meshes.
5. Reject any signature that also fires on terrain or skybox.
6. Write those into `signatures.txt` with `mode=` and `enabled=1`.
7. Set `learn=0`, `debug=0` for daily use.

## Disable Procedure

Create an empty file named `disabled` in `MODDIR`:

```sh
touch /data/adb/modules/gles_wallhack/disabled
```

The module checks this in `postAppSpecialize` and bails without hooking.
Remove the file and relaunch the game to re-enable.

## Mounting / Hardening

The module files need **not** be mounted into the app process. Zygisk Next
reads payloads from the real module path (`MODDIR/zygisk/<abi>.so`), so leaving
the module unmounted (or otherwise inaccessible to the app) is a valid
hardening step — the app cannot read or tamper with the payload `.so`, yet
Zygisk Next can still load it into the process.

## Troubleshooting

| Symptom | Likely cause | Fix |
|---------|--------------|-----|
| No effect | `disabled` file present, or `enabled=0`, or wrong signatures | Remove `disabled`, set `enabled=1`, verify `signatures.txt` hashes |
| No effect | Target process is not `com.dts.freefiremax` | Confirm process name via `ps`; the module bails on mismatch |
| Splash hang | Hook crashes before first frame | Set `debug=1`, check `logcat` and `MODDIR/log/run.log` |
| UI invisible | `mode=always` over-applies depth func | Switch to `mode=range` |
| Enemies vanish | Signature matches world geometry too | Tighten `stride`/`index_count`; reject terrain/skybox hashes |
| Crash on load | Zygisk Next not present | Install KernelSU-Next with Zygisk Next enabled |
| Crash on load | Wrong ABI .so loaded | Loader picks by `is_64_bit`; build both ABIs |

## Limitations

- Mali's TLS dispatch table shifts between `libGLES_mali.so` builds. The
  primary hook path is inline-hooking `dlsym` and `eglGetProcAddress`; some
  MediaTek internal call paths may bypass `dlsym`. TLS table patching is the
  documented supplement, not the default.
- OpenGL ES only. Vulkan is not supported.
- `replay=1` is a fallback for scenes where something draws late. Unity sorts
  opaque front-to-back, so near occluders are submitted first; replaying at
  swap time can paint players over the HUD and minimap. Default `replay=0`.
