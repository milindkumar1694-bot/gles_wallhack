#pragma once

#include <EGL/egl.h>
#include <pthread.h>

// Opaque handle for per-thread render state.
struct RenderThreadState;

// Called after eglMakeCurrent succeeds. Marks the calling thread as a render
// thread and installs per-thread draw hooks if not already installed.
// Returns the RenderThreadState for this thread, or nullptr on failure.
RenderThreadState* egl_hook_on_make_current(EGLDisplay dpy, EGLSurface draw,
                                            EGLSurface read, EGLContext ctx);

// Called before eglSwapBuffers. Returns true if this thread is a known render
// thread (has a live context). The swap hook drains the replay buffer if
// replay=1.
bool egl_hook_on_swap_buffers(EGLDisplay dpy, EGLSurface surface);

// Check if the current thread is a registered render thread.
bool egl_hook_is_render_thread();

// Get the render thread state for the current thread (or nullptr).
RenderThreadState* egl_hook_get_thread_state();

// Install inline hooks on eglMakeCurrent and eglSwapBuffers. Must be called
// after resolver hooks are installed (so we can resolve the originals).
void egl_hook_install();

// Remove hooks.
void egl_hook_remove();

// Original function pointers.
typedef EGLBoolean (*eglMakeCurrent_fn)(EGLDisplay, EGLSurface, EGLSurface, EGLContext);
typedef EGLBoolean (*eglSwapBuffers_fn)(EGLDisplay, EGLSurface);
eglMakeCurrent_fn egl_hook_orig_make_current();
eglSwapBuffers_fn egl_hook_orig_swap_buffers();
