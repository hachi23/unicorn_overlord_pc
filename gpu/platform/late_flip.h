// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include <chrono>
#include <mutex>

namespace LateFlip {
inline bool Enabled(unsigned hz, unsigned limit, int rate, bool presented, unsigned grace_us) {
    return hz == 60 && !limit && !rate && !presented && grace_us && grace_us <= 4500;
}

// Called after notifying vblank listeners. The original tick owns at most
// one presentation, and an expired tick cannot borrow a later request.
template<class Queue, class Request>
bool Take(Queue& port, Request& r, std::chrono::steady_clock::time_point deadline) {
    std::unique_lock lock{port.mutex};
    if (std::chrono::steady_clock::now() >= deadline || port.flip_rate) return false;
    if (!port.requests_cv.wait_until(lock, deadline, [&] { return !port.requests.empty(); }))
        return false;
    if (port.flip_rate || std::chrono::steady_clock::now() >= deadline) return false;
    r = port.requests.front();
    port.requests.pop_front();
    return true;
}
}
