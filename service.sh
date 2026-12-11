#!/system/bin/sh
# KernelSU service.sh — stub.
#
# This module does not run a background service. All initialization happens in
# Zygisk postAppSpecialize, which runs before the target process loads any of
# its own libraries. Nothing is needed at boot.
#
# Kept as an empty stub because KernelSU expects a service.sh entry point for
# modules that declare services; this module declares none.

exit 0
