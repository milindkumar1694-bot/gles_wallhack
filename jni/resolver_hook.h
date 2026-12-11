#pragma once

namespace zygisk {
struct Api;
}

typedef void* (*eglGetProcAddress_fn)(const char*);

// Install minimal Zygisk PLT hook ONLY on libnativeloader.so's android_dlopen_ext
// so libunity.so is patched the moment it loads (never hooking system libs'
// dlopen/dlsym or libanogs.so).
void resolver_hook_install(zygisk::Api* api);

// Patch libunity.so's GOT/PLT entries once loaded.
void resolver_hook_scan_unity();

eglGetProcAddress_fn resolver_hook_orig_eglGetProcAddress();
