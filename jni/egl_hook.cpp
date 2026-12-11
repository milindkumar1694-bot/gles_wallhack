#include "egl_hook.h"

#include <android/log.h>
#include <dlfcn.h>
#include <EGL/egl.h>
#include <pthread.h>
#include <sys/mman.h>
#include <unistd.h>

#include <unordered_map>
#include <mutex>

#include "log.h"
#include "resolver_hook.h"
#include "payload.h"

#define TAG "GLESWH"

// ---------------------------------------------------------------------------
// Per-thread render state
// ---------------------------------------------------------------------------
struct RenderThreadState {
    pthread_t tid = 0;
    EGLDisplay dpy = EGL_NO_DISPLAY;
    EGLContext ctx = EGL_NO_CONTEXT;
    EGLSurface draw = EGL_NO_SURFACE;
    EGLSurface read = EGL_NO_SURFACE;
    bool hooks_installed = false;
};

// Thread-local storage key for RenderThreadState.
static pthread_key_t g_tls_key;
static bool g_tls_key_created = false;

// Global registry of render threads (tid -> state). Protected by mutex.
static std::unordered_map<pthread_t, RenderThreadState*> g_thread_registry;
static std::mutex g_registry_mutex;

// Original egl functions.
static eglMakeCurrent_fn g_orig_make_current = nullptr;
static eglSwapBuffers_fn g_orig_swap_buffers = nullptr;

// ---------------------------------------------------------------------------
// TLS helpers
// ---------------------------------------------------------------------------
static void tls_destructor(void* ptr) {
    RenderThreadState* state = reinterpret_cast<RenderThreadState*>(ptr);
    if (state) {
        std::lock_guard<std::mutex> lk(g_registry_mutex);
        g_thread_registry.erase(state->tid);
        delete state;
    }
}

static void ensure_tls_key() {
    if (!g_tls_key_created) {
        pthread_key_create(&g_tls_key, tls_destructor);
        g_tls_key_created = true;
    }
}

static RenderThreadState* get_tls_state() {
    ensure_tls_key();
    return reinterpret_cast<RenderThreadState*>(pthread_getspecific(g_tls_key));
}

static void set_tls_state(RenderThreadState* state) {
    ensure_tls_key();
    pthread_setspecific(g_tls_key, state);
}

// ---------------------------------------------------------------------------
// Hook implementations
// ---------------------------------------------------------------------------
static EGLBoolean my_eglMakeCurrent(EGLDisplay dpy, EGLSurface draw,
                                    EGLSurface read, EGLContext ctx) {
    EGLBoolean res = g_orig_make_current(dpy, draw, read, ctx);
    if (res == EGL_TRUE) {
        RenderThreadState* state = egl_hook_on_make_current(dpy, draw, read, ctx);
        if (!state) {
            GLOGW("egl_hook: on_make_current failed");
        }
    }
    return res;
}

static EGLBoolean my_eglSwapBuffers(EGLDisplay dpy, EGLSurface surface) {
    if (egl_hook_on_swap_buffers(dpy, surface)) {
        // Render thread - swap hook may have drained replay buffer.
    }
    return g_orig_swap_buffers(dpy, surface);
}

// ---------------------------------------------------------------------------
// Public API
// ---------------------------------------------------------------------------
RenderThreadState* egl_hook_on_make_current(EGLDisplay dpy, EGLSurface draw,
                                            EGLSurface read, EGLContext ctx) {
    pthread_t tid = pthread_self();
    RenderThreadState* state = get_tls_state();
    if (!state) {
        state = new RenderThreadState();
        state->tid = tid;
        set_tls_state(state);
    }
    state->dpy = dpy;
    state->ctx = ctx;
    state->draw = draw;
    state->read = read;

    {
        std::lock_guard<std::mutex> lk(g_registry_mutex);
        g_thread_registry[tid] = state;
    }

    // Install per-thread draw hooks if not already done.
    if (!state->hooks_installed) {
        payload_install_per_thread_hooks();
        state->hooks_installed = true;
    }

    GLOGI("egl_hook: thread %lu registered as render thread (dpy=%p ctx=%p)",
          (unsigned long)tid, dpy, ctx);
    return state;
}

bool egl_hook_on_swap_buffers(EGLDisplay /*dpy*/, EGLSurface /*surface*/) {
    RenderThreadState* state = get_tls_state();
    if (!state) return false;

    // Drain replay buffer if enabled.
    payload_drain_replay_buffer();

    return true;
}

bool egl_hook_is_render_thread() {
    return get_tls_state() != nullptr;
}

RenderThreadState* egl_hook_get_thread_state() {
    return get_tls_state();
}

void egl_hook_install() {
    if (g_orig_make_current && g_orig_swap_buffers) return;

    // Resolve originals via dlsym (resolver hook already installed, so
    // dlsym goes through our hook. But we need the *real* originals, so
    // we use resolver_hook_orig_* or dlopen directly.
    void* egl_handle = dlopen("libEGL.so", RTLD_NOW | RTLD_LOCAL);
    if (!egl_handle) {
        GLOGE("egl_hook_install: dlopen libEGL.so failed");
        return;
    }
    g_orig_make_current = reinterpret_cast<eglMakeCurrent_fn>(
        dlsym(egl_handle, "eglMakeCurrent"));
    g_orig_swap_buffers = reinterpret_cast<eglSwapBuffers_fn>(
        dlsym(egl_handle, "eglSwapBuffers"));
    if (!g_orig_make_current || !g_orig_swap_buffers) {
        GLOGE("egl_hook_install: failed to resolve eglMakeCurrent/eglSwapBuffers");
        return;
    }

    // Inline hook: overwrite first instructions with branch to our hook.
#if defined(__aarch64__)
    // Same trampoline as resolver_hook.
    auto write_branch = [](void* target, void* hook) {
        uint32_t* code = reinterpret_cast<uint32_t*>(target);
        uint64_t hook_addr = reinterpret_cast<uint64_t>(hook);
        mprotect(reinterpret_cast<void*>(reinterpret_cast<uintptr_t>(target) & ~uintptr_t(0xfff)), 0x1000,
                 PROT_READ | PROT_WRITE | PROT_EXEC);
        code[0] = 0x58000051;  // ldr x17, [pc, #4]
        code[1] = 0xd61f0220;  // br x17
        *reinterpret_cast<uint64_t*>(&code[2]) = hook_addr;
        __builtin___clear_cache(reinterpret_cast<char*>(target), reinterpret_cast<char*>(target) + 16);
    };
    write_branch(reinterpret_cast<void*>(g_orig_make_current), reinterpret_cast<void*>(my_eglMakeCurrent));
    write_branch(reinterpret_cast<void*>(g_orig_swap_buffers), reinterpret_cast<void*>(my_eglSwapBuffers));
#elif defined(__ARM_ARCH)
    auto write_branch = [](void* target, void* hook) {
        uint32_t* code = reinterpret_cast<uint32_t*>(target);
        mprotect(reinterpret_cast<void*>(reinterpret_cast<uintptr_t>(target) & ~uintptr_t(0xfff)), 0x1000,
                 PROT_READ | PROT_WRITE | PROT_EXEC);
        code[0] = 0xe51ff004;  // ldr pc, [pc, #-4]
        code[1] = reinterpret_cast<uint32_t>(hook);
        __builtin___clear_cache(reinterpret_cast<char*>(target), reinterpret_cast<char*>(target) + 8);
    };
    write_branch(reinterpret_cast<void*>(g_orig_make_current), reinterpret_cast<void*>(my_eglMakeCurrent));
    write_branch(reinterpret_cast<void*>(g_orig_swap_buffers), reinterpret_cast<void*>(my_eglSwapBuffers));
#endif

    GLOGI("egl_hook_install: hooks installed");
}

void egl_hook_remove() {
    // No code restore; process lifetime.
    GLOGI("egl_hook_remove: marked removed");
}

eglMakeCurrent_fn egl_hook_orig_make_current() {
    return g_orig_make_current;
}

eglSwapBuffers_fn egl_hook_orig_swap_buffers() {
    return g_orig_swap_buffers;
}
