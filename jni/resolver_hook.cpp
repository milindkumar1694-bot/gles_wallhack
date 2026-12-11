#include <sys/types.h>
#include <zygisk.hpp>

#include "resolver_hook.h"

#include <android/dlext.h>
#include <dlfcn.h>
#include <EGL/egl.h>
#include <sys/sysmacros.h>
#include <unistd.h>

#include <cstdio>
#include <cstring>
#include <mutex>
#include <unordered_set>

#include "egl_hook.h"
#include "log.h"
#include "payload.h"
#include "plt_hook.h"

namespace {

static void* lookup_hook_for_gl_symbol(const char* name) {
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

static bool is_gles_or_egl_addr(void* addr) {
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

extern "C" void* my_dlsym(void* handle, const char* symbol) {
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

extern "C" void* my_eglGetProcAddress(const char* procname) {
    void* real_fn = reinterpret_cast<void*>(::eglGetProcAddress(procname));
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

static void scan_newly_loaded_libs();

extern "C" void* my_dlopen(const char* filename, int flag) {
    void* handle = ::dlopen(filename, flag);
    if (handle) {
        scan_newly_loaded_libs();
    }
    return handle;
}

extern "C" void* my_android_dlopen_ext(const char* filename, int flag,
                                       const android_dlextinfo* extinfo) {
    void* handle = ::android_dlopen_ext(filename, flag, extinfo);
    if (handle) {
        scan_newly_loaded_libs();
    }
    return handle;
}

static const PltHookTarget g_plt_targets[] = {
    {"dlopen",                  reinterpret_cast<void*>(&my_dlopen),                     nullptr},
    {"android_dlopen_ext",      reinterpret_cast<void*>(&my_android_dlopen_ext),         nullptr},
    {"dlsym",                   reinterpret_cast<void*>(&my_dlsym),                      nullptr},
    {"eglGetProcAddress",       reinterpret_cast<void*>(&my_eglGetProcAddress),          nullptr},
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
static constexpr size_t kPltTargetCount = sizeof(g_plt_targets) / sizeof(g_plt_targets[0]);

static void scan_newly_loaded_libs() {
    plt_hook_scan_loaded(g_plt_targets, kPltTargetCount);
}

static bool should_skip_map_path(const char* path, const char* self_path) {
    if (!path || path[0] != '/') return true;
    if (self_path && strcmp(path, self_path) == 0) return true;
    const char* base = strrchr(path, '/');
    base = base ? (base + 1) : path;
    static const char* kSkip[] = {
        "linker", "linker64", "libc.so", "libm.so", "libdl.so",
        "liblog.so", "libz.so", "libc++.so", "libc++_shared.so",
        "libGLESv1_CM.so", "libGLESv2.so", "libGLESv3.so", "libGLES_mali.so",
        nullptr
    };
    for (int i = 0; kSkip[i]; ++i) {
        if (strcmp(base, kSkip[i]) == 0) return true;
    }
    return false;
}

static std::mutex g_install_mutex;
static bool g_installed = false;

} // namespace

void resolver_hook_install(zygisk::Api* api) {
    std::lock_guard<std::mutex> lk(g_install_mutex);
    if (g_installed) return;

    if (api) {
        Dl_info self_info{};
        const char* self_path = nullptr;
        if (dladdr(reinterpret_cast<const void*>(&resolver_hook_install), &self_info)) {
            self_path = self_info.dli_fname;
        }

        FILE* fp = fopen("/proc/self/maps", "r");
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
                if (should_skip_map_path(path, self_path)) continue;

                const dev_t dev = makedev(major_dev, minor_dev);
                const ino_t ino = static_cast<ino_t>(inode);
                const uint64_t key = (static_cast<uint64_t>(dev) << 32) ^ static_cast<uint64_t>(ino);
                if (!seen_dev_ino.insert(key).second) continue;

                for (size_t i = 0; i < kPltTargetCount; ++i) {
                    api->pltHookRegister(dev, ino, g_plt_targets[i].symbol,
                                         g_plt_targets[i].new_func, nullptr);
                }
            }
            fclose(fp);
        }
        if (!api->pltHookCommit()) {
            GLOGW("resolver_hook_install: pltHookCommit returned false");
        }
    }

    // Also mark/scan currently loaded ELFs for future incremental dlopen scans.
    scan_newly_loaded_libs();

    g_installed = true;
    GLOGI("resolver_hook_install: PLT/GOT hooks installed");
}
