#!/system/bin/sh
# KernelSU customize.sh — runs after module extraction, before post-fs-data.
# Sets permissions on module artifacts and verifies Zygisk Next presence.

MODPATH="${MODPATH:-/data/adb/modules/gles_wallhack}"

# Ensure module directory exists and is accessible
chmod 0755 "$MODPATH" 2>/dev/null

# Payload shared objects: executable by the Zygisk loader, read-only otherwise
if [ -f "$MODPATH/zygisk/arm64-v8a.so" ]; then
    chmod 0755 "$MODPATH/zygisk/arm64-v8a.so"
fi
if [ -f "$MODPATH/zygisk/armeabi-v7a.so" ]; then
    chmod 0755 "$MODPATH/zygisk/armeabi-v7a.so"
fi

# Configuration files: readable by all, writable by owner
if [ -f "$MODPATH/config.txt" ]; then
    chmod 0644 "$MODPATH/config.txt"
fi
if [ -f "$MODPATH/signatures.txt" ]; then
    chmod 0644 "$MODPATH/signatures.txt"
fi

# Verify a Zygisk provider is present. KernelSU-Next with Zygisk Next must be
# installed and enabled for this module to work. Without it, abort with a clear
# message so the user knows exactly what is missing.
if [ ! -d /data/adb/zygisk ] && [ ! -d /data/adb/modules/zygisk-next ]; then
    echo "[gles_wallhack] ERROR: Zygisk Next provider not found." >&2
    echo "[gles_wallhack] Install KernelSU-Next with Zygisk Next enabled, then reinstall this module." >&2
    exit 1
fi

echo "[gles_wallhack] customize.sh: permissions set, Zygisk Next present."
