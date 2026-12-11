#!/system/bin/sh
# KernelSU uninstall.sh — runs when the module is removed.
# Clean up runtime artifacts created by the module (logs, disabled flag).

MODPATH="${MODPATH:-/data/adb/modules/gles_wallhack}"

# Remove log directory created at runtime
rm -rf "$MODPATH/log" 2>/dev/null

# Remove disabled flag if present
rm -f "$MODPATH/disabled" 2>/dev/null

echo "[gles_wallhack] uninstalled."
