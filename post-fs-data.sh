#!/system/bin/sh
# KernelSU post-fs-data.sh — defensive re-assertion of file permissions.
# Runs after filesystem is mounted. No module loading happens here; the Zygisk
# module is loaded by Zygisk Next at app specialization time.

MODPATH="${MODPATH:-/data/adb/modules/gles_wallhack}"

chmod 0755 "$MODPATH" 2>/dev/null
[ -f "$MODPATH/zygisk/arm64-v8a.so" ] && chmod 0755 "$MODPATH/zygisk/arm64-v8a.so" 2>/dev/null
[ -f "$MODPATH/zygisk/armeabi-v7a.so" ] && chmod 0755 "$MODPATH/zygisk/armeabi-v7a.so" 2>/dev/null
[ -f "$MODPATH/config.txt" ] && chmod 0644 "$MODPATH/config.txt" 2>/dev/null
[ -f "$MODPATH/signatures.txt" ] && chmod 0644 "$MODPATH/signatures.txt" 2>/dev/null

exit 0
