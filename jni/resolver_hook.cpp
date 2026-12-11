#include "resolver_hook.h"

#include <dlfcn.h>
#include <EGL/egl.h>

#include <atomic>
#include <cstring>
#include <mutex>

#include "egl_hook.h"
#include "log.h"
#include "payload.h"
#include "plt_hook.h"

namespace {

std::atomic<eglGetProcAddress_fn> g_orig_gpa{nullptr};
std::atomic<bool> g_unity_patched{false};

void* lookup_hook_for_gl_symbol(const char* name) {
    if (!name) return nullptr;
    if (strcmp(name, "glDrawElements") == 0) return reinterpret_cast<void*>(&glDrawElements_hook);
    if (strcmp(name, "glDrawArrays") == 0) return reinterpret_cast<void*>(&glDrawArrays_hook);
    if (strcmp(name, "glDrawElementsInstanced") == 0) return reinterpret_cast<void*>(&glDrawElementsInstanced_hook);
    if (strcmp(name, "glDepthFunc") == 0) return reinterpret_cast<void*>(&glDepthFunc_hook);
    if (strcmp(name, "glDepthRangef") == 0) return reinterpret_cast<void*>(&glDepthRangef_hook);
    if (strcmp(name, "glDepthMask") == 0) return reinterpret_cast<void*>(&glDepthMask_hook);
    if (strcmp(name, "glShaderSource") == 0) return reinterpret_cast<void*>(&glShaderSource_hook);
    if (strcmp(name, "glCreateShader") == 0) return reinterpret_cast<void*>(&glCreateShader_hook);
    if (strcmp(name, "glAttachShader") == 0) return reinterpret_cast<void*>(&glAttachShader_hook);
    if (strcmp(name, "glLinkProgram") == 0) return reinterpret_cast<void*>(&glLinkProgram_hook);
    if (strcmp(name, "glUseProgram") == 0) return reinterpret_cast<void*>(&glUseProgram_hook);
    if (strcmp(name, "glDeleteShader") == 0) return reinterpret_cast<void*>(&glDeleteShader_hook);
    if (strcmp(name, "glDeleteProgram") == 0) return reinterpret_cast<void*>(&glDeleteProgram_hook);
    if (strcmp(name, "glBindBuffer") == 0) return reinterpret_cast<void*>(&glBindBuffer_hook);
    if (strcmp(name, "glVertexAttribPointer") == 0) return reinterpret_cast<void*>(&glVertexAttribPointer_hook);
    if (strcmp(name, "glBindVertexBuffer") == 0) return reinterpret_cast<void*>(&glBindVertexBuffer_hook);
    return nullptr;
}

bool is_gles_or_egl_addr(void* addr) {
    if (!addr) return false;
    Dl_info dinfo{};
    if (!dladdr(addr, &dinfo) || !dinfo.dli_fname) return false;
    const char* fname = strrchr(dinfo.dli_fname, '/');
    fname = fname ? (fname + 1) : dinfo.dli_fname;
    return strstr(fname, "GLES") != nullptr ||
           strstr(fname, "EGL") != nullptr ||
           strstr(fname, "mali") != nullptr ||
           strstr(fname, "adreno") != nullptr ||
           strstr(fname, "angle") != nullptr;
}

extern "C" void* my_eglGetProcAddress(const char* procname) {
    resolver_hook_scan_unity();

    eglGetProcAddress_fn orig = resolver_hook_orig_eglGetProcAddress();
    void* real_fn = orig ? orig(procname) : nullptr;
    if (!procname) return real_fn;

    if (procname[0] == 'g' && procname[1] == 'l') {
        void* hook = lookup_hook_for_gl_symbol(procname);
        if (hook) {
            if (real_fn) payload_register_orig(procname, real_fn);
            return hook;
        }
    } else if (procname[0] == 'e' && procname[1] == 'g' && procname[2] == 'l') {
        if (strcmp(procname, "eglMakeCurrent") == 0) {
            return reinterpret_cast<void*>(&my_eglMakeCurrent);
        }
        if (strcmp(procname, "eglSwapBuffers") == 0) {
            return reinterpret_cast<void*>(&my_eglSwapBuffers);
        }
        if (strcmp(procname, "eglInitialize") == 0) {
            return reinterpret_cast<void*>(&my_eglInitialize);
        }
    }
    return real_fn;
}

// Patched ONLY into libunity.so's GOT/PLT (never system libraries).
extern "C" void* my_unity_dlsym(void* handle, const char* symbol) {
    void* real_fn = ::dlsym(handle, symbol);
    if (!symbol || !real_fn) return real_fn;

    if (symbol[0] == 'g' && symbol[1] == 'l') {
        void* hook = lookup_hook_for_gl_symbol(symbol);
        if (hook && is_gles_or_egl_addr(real_fn)) {
            payload_register_orig(symbol, real_fn);
            return hook;
        }
    } else if (symbol[0] == 'e' && symbol[1] == 'g' && symbol[2] == 'l') {
        if (strcmp(symbol, "eglGetProcAddress") == 0 && is_gles_or_egl_addr(real_fn)) {
            return reinterpret_cast<void*>(&my_eglGetProcAddress);
        }
        if (strcmp(symbol, "eglMakeCurrent") == 0 && is_gles_or_egl_addr(real_fn)) {
            return reinterpret_cast<void*>(&my_eglMakeCurrent);
        }
        if (strcmp(symbol, "eglSwapBuffers") == 0 && is_gles_or_egl_addr(real_fn)) {
            return reinterpret_cast<void*>(&my_eglSwapBuffers);
        }
        if (strcmp(symbol, "eglInitialize") == 0 && is_gles_or_egl_addr(real_fn)) {
            return reinterpret_cast<void*>(&my_eglInitialize);
        }
    }
    return real_fn;
}

const PltHookTarget g_unity_targets[] = {
    {"dlsym",                   reinterpret_cast<void*>(&my_unity_dlsym),                nullptr},
    {"eglGetProcAddress",       reinterpret_cast<void*>(&my_eglGetProcAddress),          nullptr},
    {"eglMakeCurrent",          reinterpret_cast<void*>(&my_eglMakeCurrent),             nullptr},
    {"eglSwapBuffers",          reinterpret_cast<void*>(&my_eglSwapBuffers),             nullptr},
    {"eglInitialize",           reinterpret_cast<void*>(&my_eglInitialize),              nullptr},
    {"glDrawElements",          reinterpret_cast<void*>(&glDrawElements_hook),           nullptr},
    {"glDrawArrays",            reinterpret_cast<void*>(&glDrawArrays_hook),             nullptr},
    {"glDrawElementsInstanced", reinterpret_cast<void*>(&glDrawElementsInstanced_hook),  nullptr},
    {"glDepthFunc",             reinterpret_cast<void*>(&glDepthFunc_hook),              nullptr},
    {"glDepthRangef",           reinterpret_cast<void*>(&glDepthRangef_hook),            nullptr},
    {"glDepthMask",             reinterpret_cast<void*>(&glDepthMask_hook),              nullptr},
    {"glShaderSource",          reinterpret_cast<void*>(&glShaderSource_hook),           nullptr},
    {"glCreateShader",          reinterpret_cast<void*>(&glCreateShader_hook),           nullptr},
    {"glAttachShader",          reinterpret_cast<void*>(&glAttachShader_hook),           nullptr},
    {"glLinkProgram",           reinterpret_cast<void*>(&glLinkProgram_hook),            nullptr},
    {"glUseProgram",            reinterpret_cast<void*>(&glUseProgram_hook),             nullptr},
    {"glDeleteShader",          reinterpret_cast<void*>(&glDeleteShader_hook),           nullptr},
    {"glDeleteProgram",         reinterpret_cast<void*>(&glDeleteProgram_hook),          nullptr},
    {"glBindBuffer",            reinterpret_cast<void*>(&glBindBuffer_hook),             nullptr},
    {"glVertexAttribPointer",   reinterpret_cast<void*>(&glVertexAttribPointer_hook),    nullptr},
    {"glBindVertexBuffer",      reinterpret_cast<void*>(&glBindVertexBuffer_hook),       nullptr},
};
constexpr size_t kUnityTargetCount = sizeof(g_unity_targets) / sizeof(g_unity_targets[0]);

std::mutex g_install_mutex;
bool g_installed = false;

} // namespace

void resolver_hook_set_orig_eglGetProcAddress(eglGetProcAddress_fn fn) {
    if (fn) g_orig_gpa.store(fn, std::memory_order_release);
}

eglGetProcAddress_fn resolver_hook_orig_eglGetProcAddress() {
    eglGetProcAddress_fn fn = g_orig_gpa.load(std::memory_order_acquire);
    return fn ? fn : reinterpret_cast<eglGetProcAddress_fn>(::eglGetProcAddress);
}

void resolver_hook_scan_unity() {
    if (g_unity_patched.load(std::memory_order_acquire)) return;

    // Only attempt once libunity.so is actually mapped in memory.
    void* unity = ::dlopen("libunity.so", RTLD_NOLOAD | RTLD_LOCAL);
    if (!unity) return;

    plt_hook_scan_loaded(g_unity_targets, kUnityTargetCount);
    g_unity_patched.store(true, std::memory_order_release);
    GLOGI("resolver_hook_scan_unity: patched libunity.so GOT/PLT");
}

void resolver_hook_install() {
    std::lock_guard<std::mutex> lk(g_install_mutex);
    if (g_installed) return;

    egl_hook_install(reinterpret_cast<void*>(&my_eglGetProcAddress));
    resolver_hook_scan_unity();

    g_installed = true;
    GLOGI("resolver_hook_install: hooks armed");
}
