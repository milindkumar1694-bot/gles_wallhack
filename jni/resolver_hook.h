#pragma once

// Install Dobby inline hooks on libEGL.so and patch libunity.so's GOT/PLT
// (only libunity.so is patched; system libraries and dlopen/dlsym in system
// libs are never hooked).
void resolver_hook_install();

// Scan loaded ELFs for libunity.so and patch its GOT/PLT entries.
void resolver_hook_scan_unity();

// Original eglGetProcAddress trampoline saved by Dobby.
typedef void* (*eglGetProcAddress_fn)(const char*);
void resolver_hook_set_orig_eglGetProcAddress(eglGetProcAddress_fn fn);
eglGetProcAddress_fn resolver_hook_orig_eglGetProcAddress();
