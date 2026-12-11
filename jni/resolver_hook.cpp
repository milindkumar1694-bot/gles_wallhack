#include "resolver_hook.h"

#include <android/log.h>
#include <dlfcn.h>
#include <EGL/egl.h>
#include <link.h>
#include <sys/mman.h>
#include <unistd.h>

#include <cstring>
#include <mutex>

#include "log.h"

#define TAG "GLESWH"

// ---------------------------------------------------------------------------
// Forward declarations for our interposed functions (implemented in payload.cpp)
// ---------------------------------------------------------------------------
extern "C" {
void  glDrawElements_hook(GLenum mode, GLsizei count, GLenum type, const void* indices);
void  glDrawArrays_hook(GLenum mode, GLint first, GLsizei count);
void  glDrawElementsInstanced_hook(GLenum mode, GLsizei count, GLenum type, const void* indices, GLsizei instancecount);
void  glDepthFunc_hook(GLenum func);
void  glDepthRange_hook(GLfloat n, GLfloat f);
void  glDepthMask_hook(GLboolean flag);
void  glShaderSource_hook(GLuint shader, GLsizei count, const GLchar* const* string, const GLint* length);
GLuint glCreateShader_hook(GLenum type);
}

// ---------------------------------------------------------------------------
// Target symbol set
// ---------------------------------------------------------------------------
static const char* kTargetSymbols[] = {
    "glDrawElements",
    "glDrawArrays",
    "glDrawElementsInstanced",
    "glDepthFunc",
    "glDepthRange",
    "glDepthMask",
    "glShaderSource",
    "glCreateShader",
    nullptr
};

static bool is_target_symbol(const char* name) {
    for (int i = 0; kTargetSymbols[i]; ++i) {
        if (strcmp(name, kTargetSymbols[i]) == 0) return true;
    }
    return false;
}

// ---------------------------------------------------------------------------
// Handle check: does this handle resolve to libGLESv2.so or libGLES_mali.so?
// ---------------------------------------------------------------------------
static bool is_gles_handle(void* handle) {
    if (!handle) return false;
    Dl_info info;
    if (dladdr(reinterpret_cast<void*>(1), &info)) {
        // dladdr with a non-zero address in the handle's library... but handle
        // may not be a valid code address. Instead, iterate link map.
    }
    // Use link map iteration to find the library name for this handle.
    // dlopen handles are opaque but link_map.l_addr/l_name is accessible.
    // Simpler: try to resolve a known symbol via dlsym and check its owner.
    // We'll do a heuristic: resolve "glClear" through the handle and check
    // its library name.
    void* probe = dlsym(handle, "glClear");
    if (!probe) return false;
    Dl_info dinfo;
    if (!dladdr(probe, &dinfo)) return false;
    const char* fname = strrchr(dinfo.dli_fname, '/');
    if (!fname) fname = dinfo.dli_fname;
    else fname++;
    return (strcmp(fname, "libGLESv2.so") == 0 ||
            strcmp(fname, "libGLES_mali.so") == 0);
}

// ---------------------------------------------------------------------------
// Original function pointers (saved at install)
// ---------------------------------------------------------------------------
static dlsym_fn g_orig_dlsym = nullptr;
static eglGetProcAddress_fn g_orig_eglGetProcAddress = nullptr;
static std::mutex g_install_mutex;
static bool g_installed = false;

// ---------------------------------------------------------------------------
// Arm64 trampoline: branch instruction to our hook
// ---------------------------------------------------------------------------
#if defined(__aarch64__)
// ldr x17, =target; br x17
// 8 bytes: ldr literal (PC-relative) + br
// We'll write a 12-byte sequence: ldr x17, [pc, #4]; br x17; .quad target
static void write_branch_arm64(void* target_addr, void* hook_addr) {
    // target_addr is the original function; we write a branch from there to hook_addr.
    uint32_t* code = reinterpret_cast<uint32_t*>(target_addr);
    // ldr x17, [pc, #4] -> 0x58000051 (pc+4)
    // br x17 -> 0xd61f0220
    // .quad hook_addr
    uint64_t hook = reinterpret_cast<uint64_t>(hook_addr);
    mprotect(reinterpret_cast<void*>(reinterpret_cast<uintptr_t>(target_addr) & ~uintptr_t(0xfff)), 0x1000, PROT_READ | PROT_WRITE | PROT_EXEC);
    code[0] = 0x58000051;  // ldr x17, [pc, #4]
    code[1] = 0xd61f0220;  // br x17
    *reinterpret_cast<uint64_t*>(&code[2]) = hook;
    __builtin___clear_cache(reinterpret_cast<char*>(target_addr), reinterpret_cast<char*>(target_addr) + 16);
}
#elif defined(__ARM_ARCH)
// Arm32: ldr pc, [pc, #-4] ; .word hook_addr
// 8 bytes: ldr pc, [pc, #-4] is 0xe51ff004, then the address
static void write_branch_arm32(void* target_addr, void* hook_addr) {
    uint32_t* code = reinterpret_cast<uint32_t*>(target_addr);
    mprotect(reinterpret_cast<void*>(reinterpret_cast<uintptr_t>(target_addr) & ~uintptr_t(0xfff)), 0x1000, PROT_READ | PROT_WRITE | PROT_EXEC);
    code[0] = 0xe51ff004;  // ldr pc, [pc, #-4]
    code[1] = reinterpret_cast<uint32_t>(hook_addr);
    __builtin___clear_cache(reinterpret_cast<char*>(target_addr), reinterpret_cast<char*>(target_addr) + 8);
}
#endif

// ---------------------------------------------------------------------------
// Hook implementations
// ---------------------------------------------------------------------------
static void* my_dlsym(void* handle, const char* symbol) {
    if (is_target_symbol(symbol) && is_gles_handle(handle)) {
        // Return our hook
        if (strcmp(symbol, "glDrawElements") == 0) return reinterpret_cast<void*>(glDrawElements_hook);
        if (strcmp(symbol, "glDrawArrays") == 0) return reinterpret_cast<void*>(glDrawArrays_hook);
        if (strcmp(symbol, "glDrawElementsInstanced") == 0) return reinterpret_cast<void*>(glDrawElementsInstanced_hook);
        if (strcmp(symbol, "glDepthFunc") == 0) return reinterpret_cast<void*>(glDepthFunc_hook);
        if (strcmp(symbol, "glDepthRange") == 0) return reinterpret_cast<void*>(glDepthRange_hook);
        if (strcmp(symbol, "glDepthMask") == 0) return reinterpret_cast<void*>(glDepthMask_hook);
        if (strcmp(symbol, "glShaderSource") == 0) return reinterpret_cast<void*>(glShaderSource_hook);
        if (strcmp(symbol, "glCreateShader") == 0) return reinterpret_cast<void*>(glCreateShader_hook);
    }
    return g_orig_dlsym(handle, symbol);
}

static void* my_eglGetProcAddress(const char* procname) {
    if (is_target_symbol(procname)) {
        if (strcmp(procname, "glDrawElements") == 0) return reinterpret_cast<void*>(glDrawElements_hook);
        if (strcmp(procname, "glDrawArrays") == 0) return reinterpret_cast<void*>(glDrawArrays_hook);
        if (strcmp(procname, "glDrawElementsInstanced") == 0) return reinterpret_cast<void*>(glDrawElementsInstanced_hook);
        if (strcmp(procname, "glDepthFunc") == 0) return reinterpret_cast<void*>(glDepthFunc_hook);
        if (strcmp(procname, "glDepthRange") == 0) return reinterpret_cast<void*>(glDepthRange_hook);
        if (strcmp(procname, "glDepthMask") == 0) return reinterpret_cast<void*>(glDepthMask_hook);
        if (strcmp(procname, "glShaderSource") == 0) return reinterpret_cast<void*>(glShaderSource_hook);
        if (strcmp(procname, "glCreateShader") == 0) return reinterpret_cast<void*>(glCreateShader_hook);
    }
    return g_orig_eglGetProcAddress(procname);
}

// ---------------------------------------------------------------------------
// Install / remove
// ---------------------------------------------------------------------------
void resolver_hook_install() {
    std::lock_guard<std::mutex> lk(g_install_mutex);
    if (g_installed) return;

    // Resolve originals
    g_orig_dlsym = reinterpret_cast<dlsym_fn>(dlsym(RTLD_NEXT, "dlsym"));
    void* egl_handle = dlopen("libEGL.so", RTLD_NOW | RTLD_LOCAL);
    if (egl_handle) {
        g_orig_eglGetProcAddress = reinterpret_cast<eglGetProcAddress_fn>(
            dlsym(egl_handle, "eglGetProcAddress"));
    }
    if (!g_orig_dlsym || !g_orig_eglGetProcAddress) {
        GLOGE("resolver_hook_install: failed to resolve original dlsym/eglGetProcAddress");
        return;
    }

    // Inline hook: overwrite the first instructions of dlsym and eglGetProcAddress
    // with a branch to our hook. We need RWX on the target page.
#if defined(__aarch64__)
    write_branch_arm64(reinterpret_cast<void*>(g_orig_dlsym), reinterpret_cast<void*>(my_dlsym));
    write_branch_arm64(reinterpret_cast<void*>(g_orig_eglGetProcAddress), reinterpret_cast<void*>(my_eglGetProcAddress));
#elif defined(__ARM_ARCH)
    write_branch_arm32(reinterpret_cast<void*>(g_orig_dlsym), reinterpret_cast<void*>(my_dlsym));
    write_branch_arm32(reinterpret_cast<void*>(g_orig_eglGetProcAddress), reinterpret_cast<void*>(my_eglGetProcAddress));
#endif

    g_installed = true;
    GLOGI("resolver_hook_install: hooks installed");
}

void resolver_hook_remove() {
    std::lock_guard<std::mutex> lk(g_install_mutex);
    if (!g_installed) return;
    // Restoring original code would require saving the original bytes.
    // For a Zygisk module, the process dies when the app exits, so we skip
    // restore. If needed, implement a 16-byte save/restore per target.
    g_installed = false;
    GLOGI("resolver_hook_remove: hooks marked removed (no code restore)");
}

dlsym_fn resolver_hook_orig_dlsym() {
    return g_orig_dlsym;
}

eglGetProcAddress_fn resolver_hook_orig_eglGetProcAddress() {
    return g_orig_eglGetProcAddress;
}
