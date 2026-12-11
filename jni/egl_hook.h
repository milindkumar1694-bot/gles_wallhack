#pragma once

#include <EGL/egl.h>

typedef EGLBoolean (*eglMakeCurrent_fn)(EGLDisplay, EGLSurface, EGLSurface, EGLContext);
typedef EGLBoolean (*eglSwapBuffers_fn)(EGLDisplay, EGLSurface);

extern "C" {
EGLBoolean my_eglMakeCurrent(EGLDisplay dpy, EGLSurface draw,
                             EGLSurface read, EGLContext ctx);
EGLBoolean my_eglSwapBuffers(EGLDisplay dpy, EGLSurface surface);
}

// Per-thread render status (lock-free thread_local fast check).
bool egl_hook_is_render_thread();

// Optional original pointers captured via PLT or dlsym.
void egl_hook_set_orig_make_current(void* fn);
void egl_hook_set_orig_swap_buffers(void* fn);
eglMakeCurrent_fn egl_hook_orig_make_current();
eglSwapBuffers_fn egl_hook_orig_swap_buffers();
