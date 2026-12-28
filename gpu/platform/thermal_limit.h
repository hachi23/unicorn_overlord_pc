// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include <cstdint>

namespace VwThermal {
// Android thermal status 2 is moderate and 3 is severe. Stay conservative
// until the lower status has persisted for a full minute of samples.
struct Limiter {
    unsigned cap = 0;
    unsigned pending = 0;
    int64_t since = 0;
    int64_t last = -1;

    void sample(int status, int64_t seconds, unsigned hz = 120) {
        if (status < 0) {
            last = -1;
            return;
        }
        const unsigned balanced = hz && hz % 40 == 0 ? 40 : hz && hz % 45 == 0 ? 45 : 30;
        const unsigned requested = status >= 3 ? 30 : status == 2 ? balanced : 0;
        if (last < 0 || seconds - last > 10 || requested != pending) {
            pending = requested;
            since = seconds;
        }
        last = seconds;
        if (!cap || (requested && requested <= cap) || seconds - since >= 60)
        {
            if (!requested && cap == 30 && balanced > 30) {
                cap = balanced;
                since = seconds;
            } else {
                cap = requested;
            }
        }
    }

    unsigned apply(unsigned user) const {
        return cap && (!user || cap < user) ? cap : user;
    }
};
}
