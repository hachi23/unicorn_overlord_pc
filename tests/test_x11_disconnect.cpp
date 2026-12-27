// SPDX-License-Identifier: GPL-2.0-or-later
// Linux integration test. Disconnect only a second connection owned by this
// process. Do not shut down the X server or interfere with other clients.
#include "x11_disconnect.h"
#include <X11/Xlib.h>
#include <sys/socket.h>
#include <sys/wait.h>

int main() {
    const pid_t child = fork();
    if (child < 0) return 1;
    if (child == 0) {
        alarm(10);
        if (!SDL_InitSubSystem(SDL_INIT_VIDEO)) std::_Exit(2);
        Frontend::InstallX11DisconnectHandler();
        Display* connection = XOpenDisplay(nullptr);
        if (!connection) std::_Exit(3);
        // A regular exit would destroy VideoOut::Port with active waiters.
        std::atexit([] { std::_Exit(4); });
        if (shutdown(ConnectionNumber(connection), SHUT_RDWR) != 0) std::_Exit(5);
        XSync(connection, False);
        std::_Exit(6);
    }
    int status{};
    return waitpid(child, &status, 0) == child && WIFEXITED(status) && WEXITSTATUS(status) == 24 ? 0 : 1;
}
