// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#ifdef __linux__
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <unistd.h>
#include <SDL3/SDL.h>

struct _XDisplay;
namespace Frontend {

// Xlib's default fatal I/O handler calls exit(). That runs static destructors
// while detached guest threads still wait on VideoOut::Port's condition
// variables. Like the window-close path, terminate without running destructors.
[[noreturn]] inline int X11Disconnected(_XDisplay*) {
    constexpr char message[] = "Display connection lost (X11). Ending game process.\n";
    const auto written = write(STDERR_FILENO, message, sizeof(message) - 1);
    (void)written;
    std::_Exit(24);
}

inline void InstallX11DisconnectHandler() {
    const char* driver = SDL_GetCurrentVideoDriver();
    if (!driver || std::strcmp(driver, "x11") != 0) return;
    // SDL loads Xlib dynamically. Keep the same library for the window lifetime
    // without adding a link-time X11 dependency to Wayland builds.
    using Handler = int (*)(_XDisplay*);
    using SetHandler = Handler (*)(Handler);
    static auto* xlib = SDL_LoadObject("libX11.so.6");
    auto install = xlib ? reinterpret_cast<SetHandler>(SDL_LoadFunction(xlib, "XSetIOErrorHandler")) : nullptr;
    if (install) install(X11Disconnected);
    else std::fprintf(stderr, "Window: X11 disconnect handler unavailable (%s)\n", SDL_GetError());
}

} // namespace Frontend
#endif
