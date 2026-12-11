#pragma once

#include <EGL/egl.h>

typedef EGLBoolean (*eglInitialize_fn)(EGLDisplay, EGLint*, EGLint*);
typedef EGLBoolean (*eglMakeCurrent_fn)(EGLDisplay, EGLSurface, EGLSurface, EGLContext);
typedef EGLBoolean (*eglSwapBuffers_fn)(EGLDisplay, EGLSurface);
typedef void* (*eglGetProcAddress_fn)(const char*);

extern "C" {
EGLBoolean my_eglInitialize(EGLDisplay dpy, EGLint* major, EGLint* minor);
EGLBoolean my_eglMakeCurrent(EGLDisplay dpy, EGLSurface draw,
                             EGLSurface read, EGLContext ctx);
EGLBoolean my_eglSwapBuffers(EGLDisplay dpy, EGLSurface surface);
}

// Per-thread render status (lock-free thread_local fast check).
bool egl_hook_is_render_thread();

// Install Dobby inline hooks on libEGL.so (eglInitialize, eglGetProcAddress,
// eglMakeCurrent, eglSwapBuffers).
void egl_hook_install(void* proc_addr_hook);
