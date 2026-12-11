#include <sys/types.h>
#include <zygisk.hpp>

#include "resolver_hook.h"

#include <android/dlext.h>
#include <dlfcn.h>
#include <EGL/egl.h>
#include <sys/sysmacros.h>
#include <unistd.h>

#include <atomic>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <unordered_set>

#include "egl_hook.h"
#include "log.h"
#include "payload.h"
#include "plt_hook.h"

namespace {

using android_dlopen_ext_fn = void* (*)(const char*, int, const android_dlextinfo*);
using dlopen_fn = void* (*)(const char*, int);

std::atomic<void*> g_orig_android_dlopen_ext{nullptr};
std::atomic<void*> g_orig_dlopen{nullptr};
std::atomic<void*> g_orig_gpa{nullptr};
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

extern "C" void* my_unity_eglGetProcAddress(const char* procname) {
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
            if (real_fn) egl_hook_set_orig_make_current(real_fn);
            return reinterpret_cast<void*>(&my_eglMakeCurrent);
        }
        if (strcmp(procname, "eglSwapBuffers") == 0) {
            if (real_fn) egl_hook_set_orig_swap_buffers(real_fn);
            return reinterpret_cast<void*>(&my_eglSwapBuffers);
        }
    }
    return real_fn;
}

// Patched ONLY into libunity.so's GOT/PLT.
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
            void* expected = nullptr;
            g_orig_gpa.compare_exchange_strong(expected, real_fn, std::memory_order_release);
            return reinterpret_cast<void*>(&my_unity_eglGetProcAddress);
        }
        if (strcmp(symbol, "eglMakeCurrent") == 0 && is_gles_or_egl_addr(real_fn)) {
            egl_hook_set_orig_make_current(real_fn);
            return reinterpret_cast<void*>(&my_eglMakeCurrent);
        }
        if (strcmp(symbol, "eglSwapBuffers") == 0 && is_gles_or_egl_addr(real_fn)) {
            egl_hook_set_orig_swap_buffers(real_fn);
            return reinterpret_cast<void*>(&my_eglSwapBuffers);
        }
    }
    return real_fn;
}

extern "C" void* my_main_dlopen(const char* filename, int flag) {
    void* orig_p = g_orig_dlopen.load(std::memory_order_acquire);
    dlopen_fn orig = orig_p ? reinterpret_cast<dlopen_fn>(orig_p) : ::dlopen;
    void* handle = orig(filename, flag);
    if (handle && filename && strstr(filename, "libunity.so") != nullptr) {
        resolver_hook_scan_unity();
    }
    return handle;
}

const PltHookTarget g_main_targets[] = {
    {"dlopen", reinterpret_cast<void*>(&my_main_dlopen), nullptr},
};

extern "C" void* my_nativeloader_android_dlopen_ext(const char* filename, int flag,
                                                    const android_dlextinfo* extinfo) {
    void* orig_p = g_orig_android_dlopen_ext.load(std::memory_order_acquire);
    android_dlopen_ext_fn orig = orig_p ? reinterpret_cast<android_dlopen_ext_fn>(orig_p)
                                        : ::android_dlopen_ext;
    void* handle = orig(filename, flag, extinfo);
    if (handle && filename) {
        if (strstr(filename, "libunity.so") != nullptr) {
            resolver_hook_scan_unity();
        } else if (strstr(filename, "libmain.so") != nullptr) {
            plt_hook_scan_elf("libmain.so", g_main_targets, 1);
        }
    }
    return handle;
}

const PltHookTarget g_unity_targets[] = {
    {"dlsym",                   reinterpret_cast<void*>(&my_unity_dlsym),                nullptr},
    {"eglGetProcAddress",       reinterpret_cast<void*>(&my_unity_eglGetProcAddress),    nullptr},
    {"eglMakeCurrent",          reinterpret_cast<void*>(&my_eglMakeCurrent),             nullptr},
    {"eglSwapBuffers",          reinterpret_cast<void*>(&my_eglSwapBuffers),             nullptr},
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

eglGetProcAddress_fn resolver_hook_orig_eglGetProcAddress() {
    void* p = g_orig_gpa.load(std::memory_order_acquire);
    return p ? reinterpret_cast<eglGetProcAddress_fn>(p)
             : reinterpret_cast<eglGetProcAddress_fn>(::eglGetProcAddress);
}

void resolver_hook_scan_unity() {
    if (g_unity_patched.load(std::memory_order_acquire)) return;
    plt_hook_scan_elf("libunity.so", g_unity_targets, kUnityTargetCount);
    g_unity_patched.store(true, std::memory_order_release);
    GLOGI("resolver_hook_scan_unity: patched libunity.so GOT/PLT");
}

void resolver_hook_install(zygisk::Api* api) {
    std::lock_guard<std::mutex> lk(g_install_mutex);
    if (g_installed) return;

    if (api) {
        FILE* fp = fopen("/proc/self/maps", "r");
        void* orig_ext = nullptr;
        if (fp) {
            std::unordered_set<uint64_t> seen_dev_ino;
            char line[1024];
            while (fgets(line, sizeof(line), fp)) {
                unsigned long long start = 0, end = 0, offset = 0;
                unsigned int major_dev = 0, minor_dev = 0;
                unsigned long long inode = 0;
                char perms[8]{};
                int path_off = 0;
                if (sscanf(line, "%llx-%llx %7s %llx %x:%x %llu %n",
                           &start, &end, perms, &offset,
                           &major_dev, &minor_dev, &inode, &path_off) < 7) {
                    continue;
                }
                if (inode == 0 || perms[2] != 'x') continue;
                char* path = line + path_off;
                size_t plen = strlen(path);
                while (plen > 0 && (path[plen - 1] == '\n' || path[plen - 1] == '\r')) {
                    path[--plen] = '\0';
                }
                const char* base = strrchr(path, '/');
                base = base ? (base + 1) : path;

                // Hook ONLY libnativeloader.so's android_dlopen_ext (1 library, 1 symbol).
                if (strcmp(base, "libnativeloader.so") != 0) {
                    continue;
                }

                const dev_t dev = makedev(major_dev, minor_dev);
                const ino_t ino = static_cast<ino_t>(inode);
                const uint64_t key = (static_cast<uint64_t>(dev) << 32) ^ static_cast<uint64_t>(ino);
                if (!seen_dev_ino.insert(key).second) continue;

                api->pltHookRegister(dev, ino, "android_dlopen_ext",
                                     reinterpret_cast<void*>(&my_nativeloader_android_dlopen_ext),
                                     &orig_ext);
            }
            fclose(fp);
        }

        if (!api->pltHookCommit()) {
            GLOGW("resolver_hook_install: pltHookCommit returned false");
        }

        if (orig_ext) {
            g_orig_android_dlopen_ext.store(orig_ext, std::memory_order_release);
        } else {
            g_orig_android_dlopen_ext.store(
                reinterpret_cast<void*>(&::android_dlopen_ext), std::memory_order_release);
        }
        g_orig_dlopen.store(reinterpret_cast<void*>(&::dlopen), std::memory_order_release);
    }

    g_installed = true;
    GLOGI("resolver_hook_install: armed loader trigger on libnativeloader.so");
}
