#define _GNU_SOURCE
#include <assert.h>
#include <math.h>
#include <unistd.h>
#include "../src/runtime_audio.c"

uintptr_t runtime_lookup(const RuntimeExport *table, size_t count, const char *name) {
    (void)table; (void)count; (void)name;
    return 0;
}

/* PS4 8ch order: L R C LFE SL SR BL BR. */
static void fill(float *buffer, const float frame[8]) {
    for (int f=0;f<256;++f) memcpy(buffer+f*8,frame,sizeof(float)*8);
}
static int near(float a, float b) { return fabsf(a-b)<1e-4f; }

static void test_mono(void) {
    float f[]={1,0, 0,-1, .5f,.5f, 1,-1};
    fold_mono((unsigned char *)f,4,1);
    assert(f[0]==.5f && f[1]==.5f && f[2]==-.5f && f[3]==-.5f);
    assert(f[4]==.5f && f[5]==.5f && f[6]==0 && f[7]==0);
    int16_t s[]={32767,32767, -32768,-32768, 0,32766};
    fold_mono((unsigned char *)s,3,0);
    assert(s[0]==32767 && s[1]==32767 && s[2]==-32768 && s[3]==-32768);
    assert(s[4]==16383 && s[5]==16383);
}
int main(void) {
    test_mono();
    unsetenv("VW_MONO_AUDIO");
    char path[]="/tmp/vw-audio-test-XXXXXX";
    int fd=mkstemp(path);
    assert(fd>=0);
    close(fd);
    /* SDL's disk driver writes what the device plays. It would take the port's 8 channels;
       opening it in stereo first stands in for a stereo WASAPI endpoint (mix format). */
    setenv("SDL_AUDIO_DRIVER","disk",1);
    setenv("SDL_AUDIO_DISK_OUTPUT_FILE",path,1);
    assert(SDL_InitSubSystem(SDL_INIT_AUDIO));
    const SDL_AudioSpec stereo={SDL_AUDIO_F32,2,48000};
    SDL_AudioDeviceID device=SDL_OpenAudioDevice(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK,&stereo);
    assert(device);
    setenv("VW_AUDIO_STATS","1",1);
    assert(audio_init()==0);
    int32_t handle=audio_open(0,0,0,256,48000,5); /* 8ch float */
    assert(handle>=0);
    assert(ports[handle & 0xff].downmix);

    SDL_AudioStream *stream=ports[handle & 0xff].stream;
    assert(SDL_AudioStreamDevicePaused(stream));
    assert(audio_output(handle,NULL)==0 && SDL_AudioStreamDevicePaused(stream));
    static float buffer[256*8];
    const float single[8]={.125f,-.125f};
    fill(buffer,single);
    assert(audio_output(handle,buffer)==256*8);
    assert(!SDL_AudioStreamDevicePaused(stream));
    assert(ports[handle & 0xff].stat_starved==0);
    /* Require the device to consume this sound before any second submission. */
    for (int i=0;i<100 && SDL_GetAudioStreamQueued(stream)>0;++i) usleep(5000);
    assert(SDL_GetAudioStreamQueued(stream)==0);
    static const float quiet[8]={0.5f,-0.25f,0.2f,0.9f,0.1f,0,0,0.1f};
    static const float loud[8]={0.9f,0,0.9f,0,0,0,0,0};
    fill(buffer,quiet);
    for (int i=0;i<40;++i) assert(audio_output(handle,buffer)==256*8);
    assert(ports[handle & 0xff].input.count==41*256*8);
    assert(ports[handle & 0xff].output.count==41*256*2);
    assert(ports[handle & 0xff].clipped==0);
    fill(buffer,loud);
    for (int i=0;i<40;++i) assert(audio_output(handle,buffer)==256*8);
    assert(ports[handle & 0xff].clipped==40*256);
    assert(ports[handle & 0xff].output.peak==1.0f);
    static const float silence[256*8];
    for (int i=0;i<20;++i) assert(audio_output(handle,silence)==256*8);
    usleep(200000);
    /* Rejected multi-channel changes must leave the first channel untouched. */
    Port *main_port=&ports[handle & 0xff];
    int32_t gains[8]={VOLUME_0DB/2,VOLUME_0DB+1};
    assert(audio_volume(handle,3,gains)==ERR_INVALID_VOLUME);
    assert(main_port->volume[0]==VOLUME_0DB);
    assert(audio_volume(handle,1,gains)==0);
    assert(main_port->volume[0]==VOLUME_0DB/2 && main_port->volume[1]==VOLUME_0DB);

    /* A secondary stream must not move an inactive clock backwards. */
    setenv("VW_MONO_AUDIO","1",1);
    int32_t other=audio_open(0,1,0,256,48000,1);
    assert(other>=0);
    Port *secondary=&ports[other & 0xff];
    assert(secondary->mono && !main_port->mono);
    int16_t zeros[256*2]={0};
    OutputParam batch[]={{handle,silence},{other,zeros}};
    assert(SDL_AudioStreamDevicePaused(secondary->stream));
    assert(!SDL_AudioStreamDevicePaused(stream));
    secondary->adjust_ns=-100000;
    for (int i=0;i<4;++i) assert(audio_outputs(batch,2)==512);
    assert(secondary->next_deadline_ns==0);
    uint64_t first=main_port->next_deadline_ns;
    batch[0].data=NULL;
    assert(audio_outputs(batch,2)==512);
    assert(main_port->next_deadline_ns==first);
    assert(secondary->next_deadline_ns>0 && secondary->next_deadline_ns<now_ns()+10000000);
    uint64_t second=secondary->next_deadline_ns;
    batch[1].data=NULL;
    assert(audio_outputs(batch,2)==0 && secondary->next_deadline_ns==second);
    /* Read back the actual stereo endpoint for both signed and float ports. */
    for (int i=0;i<256;++i) zeros[2*i+1]=-16384;
    for (int i=0;i<30;++i) assert(audio_output(other,zeros)==512);
    usleep(150000);
    assert(audio_close(other)==0);
    setenv("VW_AUDIO_DOWNMIX","0",1);
    int32_t surround=audio_open(0,0,0,256,48000,5);
    assert(surround>=0 && ports[surround & 0xff].mono);
    const float left_only[8]={.5f};
    fill(buffer,left_only);
    for (int i=0;i<30;++i) assert(audio_output(surround,buffer)==256*8);
    usleep(150000);
    assert(audio_close(surround)==0);
    unsetenv("VW_AUDIO_DOWNMIX");
    assert(audio_close(handle)==0);
    /* Reuse the same slot with different formats and fresh per-port state. */
    PortState state;
    uint64_t stamp;
    for (int i=0;i<4;++i) {
        assert(audio_close(handle)==ERR_NOT_OPENED);
        assert(audio_state(handle,&state)==ERR_NOT_OPENED);
        assert(audio_last_time(handle,&stamp)==ERR_NOT_OPENED);
        assert(audio_volume(handle,1,gains)==ERR_NOT_OPENED);
        assert(audio_output(handle,NULL)==ERR_NOT_OPENED);
        assert(audio_open(0,0,0,256,48000,i%2)==handle);
        assert(SDL_AudioStreamDevicePaused(main_port->stream));
        assert(audio_state(handle,NULL)==ERR_INVALID_POINTER);
        assert(audio_last_time(handle,NULL)==ERR_INVALID_POINTER);
        assert(audio_volume(handle,1,NULL)==ERR_INVALID_POINTER);
        assert(audio_state(handle,&state)==0 && state.channel==1+i%2);
        assert(audio_last_time(handle,&stamp)==0 && stamp==0);
        assert(main_port->volume[0]==VOLUME_0DB && !main_port->next_deadline_ns);
        assert(!main_port->stat_buffers && !main_port->input.count);
        assert(audio_volume(handle,1,gains)==0);
        assert(audio_output(handle,silence)==256*state.channel);
        assert(audio_last_time(handle,&stamp)==0 && stamp>0);
        assert(audio_close(handle)==0);
    }
    SDL_CloseAudioDevice(device);
    SDL_QuitSubSystem(SDL_INIT_AUDIO);
    SDL_QuitSubSystem(SDL_INIT_AUDIO);

    FILE *f=fopen(path,"rb");
    assert(f);
    float frame[2];
    int saw_single=0, saw_quiet=0, saw_loud=0, saw_s16=0, saw_float=0;
    while (fread(frame,sizeof(float),2,f)==2) {
        /* L = FL + 0.707 (C + SL + BL), R = FR + 0.707 (C + SR + BR), LFE dropped. */
        if (near(frame[0],.125f) && near(frame[1],-.125f)) ++saw_single;
        else if (near(frame[0],0.5f+0.7071f*0.3f) && near(frame[1],-0.25f+0.7071f*0.3f)) ++saw_quiet;
        else if (near(frame[0],1.0f) && near(frame[1],0.7071f*0.9f)) ++saw_loud; /* L clamped */
        else if (near(frame[0],-.25f) && near(frame[1],-.25f)) ++saw_s16;
        else if (near(frame[0],.25f) && near(frame[1],.25f)) ++saw_float;
        else assert(near(frame[0],0) && near(frame[1],0));
    }
    fclose(f);
    /* Skipping mono on quad output must keep the normal 7.1 downmix. */
    assert(SDL_InitSubSystem(SDL_INIT_AUDIO));
    const SDL_AudioSpec quad={SDL_AUDIO_F32,4,48000};
    device=SDL_OpenAudioDevice(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK,&quad);
    assert(device);
    surround=audio_open(0,0,0,256,48000,5);
    assert(surround>=0);
    Port *quad_port=&ports[surround & 0xff];
    assert(quad_port->stream && !quad_port->mono && quad_port->downmix);
    assert(audio_close(surround)==0);
    SDL_CloseAudioDevice(device);
    SDL_QuitSubSystem(SDL_INIT_AUDIO);
    /* Reopen the disk endpoint in 7.1 with mono still requested. */
    assert(SDL_InitSubSystem(SDL_INIT_AUDIO));
    const SDL_AudioSpec eight={SDL_AUDIO_F32,8,48000};
    device=SDL_OpenAudioDevice(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK,&eight);
    assert(device);
    surround=audio_open(0,0,0,256,48000,5);
    assert(surround>=0);
    Port *port=&ports[surround & 0xff];
    assert(port->stream && !port->mono && !port->downmix);
    const float distinct[8]={.5f,-.25f,.125f,0,.1f,.2f,.3f,.4f};
    fill(buffer,distinct);
    for (int i=0;i<12;++i) assert(audio_output(surround,buffer)==256*8);
    usleep(150000);
    assert(audio_close(surround)==0);
    SDL_CloseAudioDevice(device);
    SDL_QuitSubSystem(SDL_INIT_AUDIO);
    f=fopen(path,"rb");
    assert(f);
    float output[8];
    int preserved=0;
    while (fread(output,sizeof(float),8,f)==8) {
        if (near(output[0],0)) continue;
        assert(near(output[0],.5f) && near(output[1],-.25f) && near(output[2],.125f));
        assert(near(output[4],.3f) && near(output[5],.4f) && near(output[6],.1f) && near(output[7],.2f));
        ++preserved;
    }
    fclose(f);
    assert(preserved>=256);
    unlink(path);
    printf("audio test: %d mixed frames, %d clamped frames\n",saw_quiet,saw_loud);
    assert(saw_single==256);
    assert(saw_quiet>=256*30 && saw_loud>=256*30);
    assert(saw_s16>=256*20 && saw_float>=256*20);
    puts("audio test passed");
    return 0;
}
