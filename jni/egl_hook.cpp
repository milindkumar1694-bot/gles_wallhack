#include "egl_hook.h"

#include <dlfcn.h>
#include <dobby.h>
#include <EGL/egl.h>

#include <atomic>
#include <mutex>

#include "log.h"
#include "payload.h"
#include "resolver_hook.h"

namespace {

thread_local bool t_is_render_thread = false;

eglInitialize_fn g_orig_initialize = nullptr;
eglMakeCurrent_fn g_orig_make_current = nullptr;
eglSwapBuffers_fn g_orig_swap_buffers = nullptr;
eglGetProcAddress_fn g_orig_get_proc_address = nullptr;

std::mutex g_egl_install_mutex;
bool g_egl_installed = false;

} // namespace

bool egl_hook_is_render_thread() {
    return t_is_render_thread;
}

extern "C" EGLBoolean my_eglInitialize(EGLDisplay dpy, EGLint* major, EGLint* minor) {
    resolver_hook_scan_unity();
    eglInitialize_fn orig = g_orig_initialize ? g_orig_initialize : ::eglInitialize;
    return orig(dpy, major, minor);
}

extern "C" EGLBoolean my_eglMakeCurrent(EGLDisplay dpy, EGLSurface draw,
                                        EGLSurface read, EGLContext ctx) {
    resolver_hook_scan_unity();
    eglMakeCurrent_fn orig = g_orig_make_current ? g_orig_make_current : ::eglMakeCurrent;
    const EGLBoolean res = orig(dpy, draw, read, ctx);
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
    eglSwapBuffers_fn orig = g_orig_swap_buffers ? g_orig_swap_buffers : ::eglSwapBuffers;
    return orig(dpy, surface);
}

void egl_hook_install(void* proc_addr_hook) {
    std::lock_guard<std::mutex> lk(g_egl_install_mutex);
    if (g_egl_installed) return;

    void* egl = ::dlopen("libEGL.so", RTLD_NOLOAD | RTLD_LOCAL);
    if (!egl) egl = ::dlopen("libEGL.so", RTLD_NOW | RTLD_LOCAL);
    if (!egl) {
        GLOGE("egl_hook_install: failed to open libEGL.so");
        return;
    }

    void* fn_init = ::dlsym(egl, "eglInitialize");
    void* fn_mc = ::dlsym(egl, "eglMakeCurrent");
    void* fn_sb = ::dlsym(egl, "eglSwapBuffers");
    void* fn_gpa = ::dlsym(egl, "eglGetProcAddress");

    if (fn_init) {
        DobbyHook(fn_init, reinterpret_cast<void*>(&my_eglInitialize),
                  reinterpret_cast<void**>(&g_orig_initialize));
    }
    if (fn_mc) {
        DobbyHook(fn_mc, reinterpret_cast<void*>(&my_eglMakeCurrent),
                  reinterpret_cast<void**>(&g_orig_make_current));
    }
    if (fn_sb) {
        DobbyHook(fn_sb, reinterpret_cast<void*>(&my_eglSwapBuffers),
                  reinterpret_cast<void**>(&g_orig_swap_buffers));
    }
    if (fn_gpa && proc_addr_hook) {
        DobbyHook(fn_gpa, proc_addr_hook,
                  reinterpret_cast<void**>(&g_orig_get_proc_address));
        resolver_hook_set_orig_eglGetProcAddress(g_orig_get_proc_address);
    }

    g_egl_installed = true;
    GLOGI("egl_hook_install: Dobby hooks installed on libEGL.so");
}
