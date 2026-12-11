#!/system/bin/sh
# KernelSU customize.sh — runs after module extraction, before post-fs-data.
# Sets permissions on module artifacts and checks Zygisk provider presence.

MODPATH="${MODPATH:-/data/adb/modules/gles_wallhack}"

log_msg() {
    if command -v ui_print >/dev/null 2>&1; then
        ui_print "$1"
    else
        echo "$1"
    fi
}

# Ensure module directory and payload libraries have proper permissions
chmod 0755 "$MODPATH" 2>/dev/null
chmod 0755 "$MODPATH/zygisk" 2>/dev/null

if [ -f "$MODPATH/zygisk/arm64-v8a.so" ]; then
    chmod 0755 "$MODPATH/zygisk/arm64-v8a.so"
fi
if [ -f "$MODPATH/zygisk/armeabi-v7a.so" ]; then
    chmod 0755 "$MODPATH/zygisk/armeabi-v7a.so"
fi
if [ -f "$MODPATH/config.txt" ]; then
    chmod 0644 "$MODPATH/config.txt"
fi
if [ -f "$MODPATH/signatures.txt" ]; then
    chmod 0644 "$MODPATH/signatures.txt"
fi

# Detect Zygisk provider (Zygisk Next uses /data/adb/modules/zygisksu)
ZYGISK_PROVIDER=""
for p in \
    /data/adb/modules/zygisksu \
    /data/adb/modules_update/zygisksu \
    /data/adb/modules/zygisknext \
    /data/adb/modules/zygisk-next \
    /data/adb/modules/zygisk_next \
    /data/adb/modules/rezygisk \
    /data/adb/modules/neozygisk \
    /data/adb/zygisk; do
    if [ -d "$p" ] && [ ! -f "$p/disable" ] && [ ! -f "$p/remove" ]; then
        ZYGISK_PROVIDER="$p"
        break
    fi
done

if [ -z "$ZYGISK_PROVIDER" ] && command -v znctl >/dev/null 2>&1; then
    ZYGISK_PROVIDER="znctl"
fi

if [ -n "$ZYGISK_PROVIDER" ]; then
    log_msg "[gles_wallhack] Detected Zygisk provider: $ZYGISK_PROVIDER"
else
    log_msg "[gles_wallhack] Warning: No known Zygisk provider directory found; ensure Zygisk Next (zygisksu) is installed and enabled."
fi

log_msg "[gles_wallhack] Installation complete."
