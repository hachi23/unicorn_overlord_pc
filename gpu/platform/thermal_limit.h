// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include <cstdint>

namespace VwThermal {
// Android thermal status 2 is moderate and 3 is severe. Stay conservative
// until the lower status has persisted for a full minute of samples.
struct Limiter {
    unsigned cap = 0;
    unsigned refresh = 0;
    unsigned pending = 0;
    int64_t since = 0;
    int64_t last = -1;

    void sample(int status, int64_t seconds, unsigned hz = 120) {
        if (status < 0) {
            refresh = hz;
            last = -1;
            return;
        }
        const unsigned balanced = hz && hz % 40 == 0 ? 40 : hz && hz % 45 == 0 ? 45 : 30;
        // Track the next attainable step, so further cooling keeps its credit.
        if (cap > balanced) cap = balanced;
        const unsigned requested = status >= 3 ? 30 : status == 2 ? balanced : 0;
        const unsigned target = !requested && cap == 30 && balanced > 30 ? balanced : requested;
        if (last < 0 || seconds < last || seconds - last > 10 ||
            hz != refresh || target != pending) {
            since = seconds;
        }
        refresh = hz;
        last = seconds;
        pending = target;
        if (!cap || (target && target <= cap) || seconds - since >= 60) {
            cap = target;
            pending = requested; // Start the next minute at the step boundary.
            since = seconds;
        }
    }

    unsigned apply(unsigned user) const {
        return cap && (!user || cap < user) ? cap : user;
    }
};
}
