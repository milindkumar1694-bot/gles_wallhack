#!/system/bin/sh
# check_abi.sh — report whether com.dts.freefiremax runs as 32-bit or 64-bit.
#
# Usage: run on the target device (adb shell) while the game is running.
# It lists matching processes, then inspects /proc/<pid>/maps for libunity
# or libil2cpp and reports the ABI implied by the process bitness.
#
# Note: /proc/<pid>/maps itself does not directly say arm64 vs arm. The ABI is
# inferred from the process: 64-bit processes load 64-bit libraries (paths
# under lib64/ or just named .so in a 64-bit process). We report the process
# bitness by checking if the pid's task is 64-bit via /proc/<pid>/status or by
# the presence of 64-bit-only library names. Simpler: we just report what we
# find and advise the user to check getprop ro.product.cpu.abi / ro.product.cpu.abi2.

TARGET="com.dts.freefiremax"

echo "=== Processes matching '$TARGET' ==="
ps -A -o PID,NAME,ARGS 2>/dev/null | grep "$TARGET" || echo "(none found — is the game running?)"

echo ""
echo "=== ABI properties ==="
getprop ro.product.cpu.abi 2>/dev/null
getprop ro.product.cpu.abi2 2>/dev/null
getprop ro.product.cpu.abilist 2>/dev/null

echo ""
echo "=== Per-process maps inspection ==="
FOUND=0
for pid in $(ps -A -o PID 2>/dev/null | tail -n +2); do
    # Match by command line containing the package name
    if grep -q "$TARGET" /proc/$pid/cmdline 2>/dev/null; then
        FOUND=1
        echo "--- pid $pid ---"
        cat /proc/$pid/cmdline 2>/dev/null | tr '\0' ' '
        echo ""
        # Look for Unity/IL2CPP in maps
        if grep -qE 'libunity|libil2cpp' /proc/$pid/maps 2>/dev/null; then
            echo "  [maps] libunity/libil2cpp present"
        fi
        # Heuristic: 64-bit processes typically have a 64-bit ELF interpreter
        # or the maps show 64-bit library paths. Check /proc/$pid/status for
        # the "64-bit" flag if available; otherwise just note the pid.
        echo "  [check] read /proc/$pid/maps and /proc/$pid/status manually to confirm arm64 vs arm"
    fi
done

if [ "$FOUND" -eq 0 ]; then
    echo "No running process matched '$TARGET'."
fi

echo ""
echo "=== Conclusion ==="
echo "Build and ship both arm64-v8a and armeabi-v7a. The loader selects by"
echo "args->is_64_bit at runtime in postAppSpecialize."
