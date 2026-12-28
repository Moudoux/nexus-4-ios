/* The few functions of EGL that mesa_triangle.c calls, by user/gl/start.c: so the same program runs on our stand-in for libdrm. */
#include <EGL/egl.h>
#include "start.h"
EGLDisplay eglGetPlatformDisplay(EGLenum platform, void *native, const EGLAttrib *list) { (void)platform; (void)native; (void)list; return (EGLDisplay)1; }
EGLBoolean eglInitialize(EGLDisplay d, EGLint *major, EGLint *minor) { (void)d; (void)major; (void)minor; return 1; }
EGLBoolean eglBindAPI(EGLenum api) { (void)api; return 1; }
EGLBoolean eglChooseConfig(EGLDisplay d, const EGLint *list, EGLConfig *configs, EGLint size, EGLint *n) { (void)d; (void)list; (void)configs; (void)size; *n = 1; return 1; }
EGLContext eglCreateContext(EGLDisplay d, EGLConfig c, EGLContext shared, const EGLint *list) { (void)d; (void)c; (void)shared; (void)list; return (EGLContext)1; }
EGLBoolean eglMakeCurrent(EGLDisplay d, EGLSurface draw, EGLSurface read, EGLContext c) { (void)d; (void)draw; (void)read; (void)c; return !mesa_start(); }
EGLint eglGetError(void) { return 0; }
