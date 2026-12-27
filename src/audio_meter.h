/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef VW_AUDIO_METER_H
#define VW_AUDIO_METER_H

#include <stdint.h>
#include <string.h>

/* Input power and first-difference power before AudioOut volume or downmix.
 * Difference/power is gain-independent for a constant gain. Compare the same
 * passage twice, since different arrangements also change the ratio. */
typedef struct {
    double power, difference, last[8];
    unsigned frames;
    int started;
} AudioMeter;

static inline void meter_input(AudioMeter *m, const void *data, int frames, int channels, int is_float) {
    const unsigned char *p=data;
    for (int f=0;f<frames;++f) {
        for (int c=0;c<channels;++c) {
            float sample;
            if (is_float) { memcpy(&sample,p,4); p+=4; }
            else { int16_t s; memcpy(&s,p,2); p+=2; sample=s/32768.0f; }
            double delta=sample-m->last[c];
            if (m->started) m->difference+=delta*delta;
            m->power+=(double)sample*sample;
            m->last[c]=sample;
        }
        m->started=1;
        ++m->frames;
    }
}
#endif
