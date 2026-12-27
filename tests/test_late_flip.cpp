// SPDX-License-Identifier: GPL-2.0-or-later
#include "gpu/platform/late_flip.h"
#include <cassert>
#include <condition_variable>
#include <deque>
#include <thread>

int main() {
    using namespace std::chrono_literals;
    using Clock = std::chrono::steady_clock;
    assert(LateFlip::Enabled(60, 0, 0, false, 3000));
    assert(LateFlip::Enabled(60, 0, 0, false, 4500));
    assert(!LateFlip::Enabled(60, 0, 0, false, 0));
    assert(!LateFlip::Enabled(60, 0, 0, false, 4501));
    assert(!LateFlip::Enabled(60, 0, 0, true, 2500));
    assert(!LateFlip::Enabled(60, 60, 0, false, 2500));
    assert(!LateFlip::Enabled(60, 0, 1, false, 2500));
    assert(!LateFlip::Enabled(90, 0, 0, false, 2500));
    struct {
        std::mutex mutex;
        std::condition_variable requests_cv;
        std::deque<int> requests{1,2};
        int flip_rate{};
    } port;
    int result = 0;
    assert(!LateFlip::Take(port, result, Clock::now()-1ms));
    assert(LateFlip::Take(port, result, Clock::now()+1s) && result == 1);
    assert(port.requests.size() == 1);
    port.flip_rate = 1;
    assert(!LateFlip::Take(port, result, Clock::now()+1s));
    port.flip_rate = 0;
    port.requests.clear();
    assert(!LateFlip::Take(port, result, Clock::now()+1ms));
    std::thread producer([&] {
        std::lock_guard lock{port.mutex};
        port.requests.push_back(3);
        port.requests_cv.notify_one();
    });
    assert(LateFlip::Take(port, result, Clock::now()+1s) && result == 3);
    producer.join();
}
