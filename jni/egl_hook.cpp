#include "egl_hook.h"

#include <dlfcn.h>
#include <EGL/egl.h>
#include <atomic>

#include "log.h"
#include "payload.h"

namespace {

thread_local bool t_is_render_thread = false;
std::atomic<void*> g_orig_make_current{nullptr};
std::atomic<void*> g_orig_swap_buffers{nullptr};

} // namespace

void egl_hook_set_orig_make_current(void* fn) {
    if (!fn || fn == reinterpret_cast<void*>(&my_eglMakeCurrent)) return;
    void* expected = nullptr;
    g_orig_make_current.compare_exchange_strong(expected, fn, std::memory_order_release);
}

void egl_hook_set_orig_swap_buffers(void* fn) {
    if (!fn || fn == reinterpret_cast<void*>(&my_eglSwapBuffers)) return;
    void* expected = nullptr;
    g_orig_swap_buffers.compare_exchange_strong(expected, fn, std::memory_order_release);
}

eglMakeCurrent_fn egl_hook_orig_make_current() {
    void* p = g_orig_make_current.load(std::memory_order_acquire);
    return p ? reinterpret_cast<eglMakeCurrent_fn>(p) : ::eglMakeCurrent;
}

eglSwapBuffers_fn egl_hook_orig_swap_buffers() {
    void* p = g_orig_swap_buffers.load(std::memory_order_acquire);
    return p ? reinterpret_cast<eglSwapBuffers_fn>(p) : ::eglSwapBuffers;
}

bool egl_hook_is_render_thread() {
    return t_is_render_thread;
}

extern "C" EGLBoolean my_eglMakeCurrent(EGLDisplay dpy, EGLSurface draw,
                                        EGLSurface read, EGLContext ctx) {
    const EGLBoolean res = egl_hook_orig_make_current()(dpy, draw, read, ctx);
    if (res == EGL_TRUE) {
        if (ctx != EGL_NO_CONTEXT) {
            if (!t_is_render_thread) {
                t_is_render_thread = true;
                GLOGI("egl_hook: registered render thread (dpy=%p ctx=%p)", dpy, ctx);
            }
            payload_ensure_gl_originals();
        } else {
            t_is_render_thread = false;
        }
    }
    return res;
}

extern "C" EGLBoolean my_eglSwapBuffers(EGLDisplay dpy, EGLSurface surface) {
    if (t_is_render_thread) {
        payload_drain_replay_buffer();
    }
    return egl_hook_orig_swap_buffers()(dpy, surface);
}
