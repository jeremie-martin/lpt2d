#pragma once

#include <EGL/egl.h>

class HeadlessGL {
public:
    ~HeadlessGL();

    bool init();
    void shutdown();
    bool make_current(); // on this thread; fails while it is current on another
    void release();      // from this thread

private:
    EGLDisplay display_ = EGL_NO_DISPLAY;
    EGLContext context_ = EGL_NO_CONTEXT;
    EGLSurface surface_ = EGL_NO_SURFACE;
    bool counted_ = false; // among the users of the display
};
