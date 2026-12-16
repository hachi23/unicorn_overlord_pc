/* SPDX-License-Identifier: GPL-2.0-or-later */
#include <assert.h>
#include "../src/audio_meter.h"

int main(void) {
    AudioMeter a={0}, b={0}, quiet={0};
    const float stereo[]={0.5f,-0.5f,0.5f,-0.5f,-0.5f,0.5f};
    const int16_t half[]={8192,-8192,8192,-8192,-8192,8192};
    meter_input(&a,stereo,2,2,1);
    assert(a.difference==0 && a.frames==2);
    meter_input(&a,stereo+4,1,2,1);
    meter_input(&b,half,3,2,0);
    assert(a.power==1.5 && a.difference==2 && a.frames==3);
    assert(a.power==4*b.power && a.difference==4*b.difference);
    const float silence[16]={0};
    meter_input(&quiet,silence,2,8,1);
    assert(quiet.power==0 && quiet.difference==0);
    return 0;
}
