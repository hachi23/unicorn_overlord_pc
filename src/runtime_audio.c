/* libSceAudioOut on SDL3 audio streams. sceAudioOutOutput returns once per
 * buffer period on a steady clock, like PS4 hardware: FMOD's output thread
 * reads 256-frame slots out of its mixer's 512-frame ring, and returning in
 * bursts (whenever the device pulls a quantum) lets it overtake the mixer and
 * play stale halves - a click every 10.7 ms. The lowest SDL queue level of
 * each window is steered to two buffers (silence prefill on underrun, ±3%
 * cadence corrections), which also absorbs device clock drift. Without an audio device (headless runs, VW_AUDIO=none)
 * ports only follow the clock. */
#define _GNU_SOURCE
#include "runtime.h"
#include <stdio.h>
#include <stdatomic.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <pthread.h>
#include <time.h>
#include <SDL3/SDL.h>

#define PORTS 25
#define ERR_NOT_OPENED ((int32_t)0x80260001)
#define ERR_INVALID_PORT ((int32_t)0x80260003)
#define ERR_INVALID_POINTER ((int32_t)0x80260004)
#define ERR_PORT_FULL ((int32_t)0x80260005)
#define ERR_INVALID_SIZE ((int32_t)0x80260006)
#define ERR_INVALID_FORMAT ((int32_t)0x80260007)
#define ERR_INVALID_FREQ ((int32_t)0x80260008)
#define ERR_INVALID_VOLUME ((int32_t)0x80260009)
#define ERR_INVALID_TYPE ((int32_t)0x8026000A)
#define ERR_ALREADY_INIT ((int32_t)0x8026000E)
#define ERR_NOT_INIT ((int32_t)0x8026000F)
#define VOLUME_0DB 32768

typedef struct { double squares; float peak; size_t count; } Levels;

static void measure(Levels *level, const unsigned char *data, size_t count, int is_float) {
    for (size_t i=0;i<count;++i) {
        float sample;
        if (is_float) memcpy(&sample,data+4*i,4);
        else {
            int16_t v;
            memcpy(&v,data+2*i,2);
            sample=v/32768.0f;
        }
        level->squares+=(double)sample*sample;
        if (fabsf(sample)>level->peak) level->peak=fabsf(sample);
    }
    level->count+=count;
}

static void fold_mono(unsigned char *data, int frames, int is_float) {
    for (int i=0;i<frames;++i) {
        if (is_float) {
            float pair[2];
            memcpy(pair,data+8*i,sizeof(pair));
            pair[0]=pair[1]=0.5f*pair[0]+0.5f*pair[1];
            memcpy(data+8*i,pair,sizeof(pair));
        } else {
            int16_t pair[2];
            memcpy(pair,data+4*i,sizeof(pair));
            pair[0]=pair[1]=(int16_t)(((int32_t)pair[0]+pair[1])/2);
            memcpy(data+4*i,pair,sizeof(pair));
        }
    }
}

typedef struct {
    int used, type, channels, is_float, frames, sample_bytes, std_layout;
    int downmix;                    /* 8ch port on a stereo/mono device: mixed to stereo here */
    int32_t volume[8];
    SDL_AudioStream *stream;
    int prime_frames; /* nonzero until the first submission resumes the stream */
    uint64_t next_deadline_ns; /* next return of sceAudioOutOutput */
    int64_t adjust_ns; int window_min, window_count; /* queue level control */
    uint64_t last_output_us;
    pthread_mutex_t lock;
    FILE *dump;                     /* VW_AUDIO_DUMP: raw converted PCM per port */
    int mono, stats;
    Levels input, output;
    unsigned clipped;
    uint64_t stat_start_ns, stat_last_ns, stat_max_gap_ns; /* VW_AUDIO_STATS */
    unsigned stat_starved, stat_buffers; int stat_min_queued;
} Port;
typedef struct { uint16_t output; uint8_t channel, reserved; int16_t volume; uint16_t reroute; uint64_t flag, reserved64[2]; } PortState;
_Static_assert(sizeof(PortState)==32,"AudioOut port state layout");

static pthread_mutex_t table_lock=PTHREAD_MUTEX_INITIALIZER;
static Port ports[PORTS];
static atomic_int initialized;
static int sdl_ready=-1;
static atomic_size_t buffers_out, ports_opened;

static uint64_t now_ns(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC,&t); return (uint64_t)t.tv_sec*1000000000u+(uint64_t)t.tv_nsec; }
static void sleep_until(uint64_t deadline) {
#ifdef _WIN32
    /* winpthreads' clock_nanosleep only takes CLOCK_REALTIME (EINVAL otherwise). */
    for (uint64_t now=now_ns(); now<deadline; now=now_ns()) compat_sleep_ns(deadline-now);
#else
    struct timespec t={(time_t)(deadline/1000000000u),(long)(deadline%1000000000u)};
    while (clock_nanosleep(CLOCK_MONOTONIC,TIMER_ABSTIME,&t,NULL)) {}
#endif
}
static int sdl_audio(void) {
    if (sdl_ready<0) {
        const char *mode=getenv("VW_AUDIO");
        sdl_ready = (!mode || strcmp(mode,"none")) && SDL_InitSubSystem(SDL_INIT_AUDIO);
        printf("Runtime: audio backend %s\n", sdl_ready ? SDL_GetCurrentAudioDriver() : "timer (silent)");
    }
    return sdl_ready;
}
static int port_range(int type, int *first, int *last) {
    switch (type) {
    case 0: *first=0; *last=7; return 1;      /* main */
    case 1: *first=8; *last=8; return 1;      /* bgm */
    case 2: *first=9; *last=12; return 1;     /* voice */
    case 3: *first=13; *last=16; return 1;    /* personal */
    case 4: *first=17; *last=20; return 1;    /* pad speaker */
    case 126: *first=21; *last=22; return 1;  /* audio3d */
    case 127: *first=23; *last=24; return 1;  /* aux */
    default: return 0;
    }
}
static Port *port_of(int32_t handle, int32_t *error) {
    int id=handle & 0xff;
    if ((handle & 0x3f000000)!=0x20000000 || id>=PORTS) { *error=ERR_INVALID_PORT; return NULL; }
    if (!ports[id].used) { *error=ERR_NOT_OPENED; return NULL; }
    return &ports[id];
}

/* Hold table_lock until the port is locked so close can drain all users
   before destroying the mutex. Never reacquire table_lock from a port. */
static Port *lock_port(int32_t handle, int32_t *error) {
    pthread_mutex_lock(&table_lock);
    Port *p=port_of(handle,error);
    if (p) pthread_mutex_lock(&p->lock);
    pthread_mutex_unlock(&table_lock);
    return p;
}

static void stream_failed(Port *p) {
    fprintf(stderr,"Runtime: SDL audio stream failed (%s); port %d uses the timer sink\n",SDL_GetError(),(int)(p-ports));
    if (p->stream) SDL_DestroyAudioStream(p->stream);
    p->stream=NULL;
    p->downmix=p->mono=0;
}

static ABI int32_t audio_init(void) {
    return atomic_exchange(&initialized,1) ? ERR_ALREADY_INIT : 0;
}
static ABI int32_t audio_open(int32_t user, int32_t type, int32_t index, uint32_t length, uint32_t freq, uint32_t param) {
    (void)user; (void)index;
    if (!initialized) return ERR_NOT_INIT;
    if (!length || length>2048 || (length & 0xff)) return ERR_INVALID_SIZE;
    if (freq!=48000) return ERR_INVALID_FREQ;
    uint32_t format=param & 0xff;
    if (format>7) return ERR_INVALID_FORMAT;
    int first, last;
    if (!port_range(type,&first,&last)) return ERR_INVALID_TYPE;
    static const int channels[8]={1,2,8,1,2,8,8,8};
    pthread_mutex_lock(&table_lock);
    int id=-1;
    for (int i=first;i<=last;++i) if (!ports[i].used) { id=i; break; }
    if (id<0) { pthread_mutex_unlock(&table_lock); return ERR_PORT_FULL; }
    Port *p=&ports[id];
    memset(p,0,sizeof(*p));
    if (pthread_mutex_init(&p->lock,NULL)) { pthread_mutex_unlock(&table_lock); return ERR_PORT_FULL; }
    p->used=1; p->type=type; p->channels=channels[format]; p->is_float=format>=3 && format!=6;
    p->sample_bytes=p->is_float ? 4 : 2; p->frames=(int)length; p->std_layout=format>=6;
    for (int c=0;c<8;++c) p->volume[c]=VOLUME_0DB;
    if (sdl_audio()) {
        SDL_AudioSpec spec={p->is_float ? SDL_AUDIO_F32 : SDL_AUDIO_S16, p->channels, 48000};
        /* The dummy driver otherwise adopts the game's eight-channel request.
           Open a stereo endpoint first only for the isolated audio check. */
        SDL_AudioDeviceID endpoint=0;
        const char *backend=getenv("VW_AUDIO");
        const char *driver=SDL_GetCurrentAudioDriver();
        if (driver && backend && !strcmp(backend,"dummy-stereo") && !strcmp(driver,"dummy")) {
            const SDL_AudioSpec stereo={SDL_AUDIO_F32,2,48000};
            endpoint=SDL_OpenAudioDevice(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK,&stereo);
        }
        p->stream=SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK,&spec,NULL,NULL);
        if (endpoint) SDL_CloseAudioDevice(endpoint);
        if (p->stream) {
            /* SDL's own 7.1-to-stereo matrix keeps 0.212 of FL/FR (-13.5 dB) so that nothing can
               clip; the game mixes nearly everything into FL/FR, so on a stereo device (WASAPI
               opens the endpoint's mix format) it played far too quietly. VW_AUDIO_DOWNMIX=0
               leaves the conversion to SDL unless mono needs the stereo mix. */
            p->prime_frames=p->frames;
            SDL_AudioSpec device; int device_frames=0;
            const char *mode=getenv("VW_AUDIO_DOWNMIX");
            const char *mono=getenv("VW_MONO_AUDIO");
            if (SDL_GetAudioDeviceFormat(SDL_GetAudioStreamDevice(p->stream),&device,&device_frames)) {
                printf("Runtime: audio device %d ch, %d Hz, %d frames\n",device.channels,device.freq,device_frames);
                /* Allow one device pull plus a 256-frame scheduling margin.
                   Limit added silence to 32 ms or the existing one-buffer floor. */
                if (device.freq>0 && device_frames>0) {
                    int64_t prime=((int64_t)device_frames*48000+device.freq-1)/device.freq+256;
                    if (prime>1536) prime=1536;
                    if (prime>p->frames) p->prime_frames=(int)prime;
                }
                const int requested=mono && !strcmp(mono,"1");
                if (requested && device.channels>2) {
                    printf("Runtime: VW_MONO_AUDIO=1 skipped for %d-channel output to preserve surround audio\n",device.channels);
                } else {
                    p->mono=requested && device.channels>0 && (p->channels==2 || p->channels==8);
                }
                p->downmix=p->channels==8 && device.channels<6 && (p->mono || !(mode && mode[0]=='0'));
            }
            if (p->downmix) spec.channels=2;
            if (p->downmix && !SDL_SetAudioStreamFormat(p->stream,&spec,NULL)) stream_failed(p);
        } else stream_failed(p);
    }
    if (p->mono) printf("Runtime: audio port %d mono enabled\n",id);
    p->stats=getenv("VW_AUDIO_STATS")!=NULL;
    const char *dump=getenv("VW_AUDIO_DUMP");
    if (dump) {
        char path[4096];
        snprintf(path,sizeof(path),"%s.port%d.%dch.%s",dump,id,p->channels,p->is_float ? "f32" : "s16");
        p->dump=fopen(path,"wb");
    }
    ++ports_opened;
    printf("Runtime: audio port %d opened (type %d, %d ch, %s, %u frames%s)\n",id,type,p->channels,p->is_float ? "float" : "s16",length,
           p->downmix ? ", mixed to stereo" : "");
    pthread_mutex_unlock(&table_lock);
    return (type<<16) | id | 0x20000000;
}
static ABI int32_t audio_close(int32_t handle) {
    pthread_mutex_lock(&table_lock);
    int32_t error=0;
    Port *p=port_of(handle,&error);
    if (p) {
        pthread_mutex_lock(&p->lock);
        if (p->stream) SDL_DestroyAudioStream(p->stream);
        if (p->dump) fclose(p->dump);
        p->dump=NULL;
        p->stream=NULL; p->used=0;
        pthread_mutex_unlock(&p->lock);
        pthread_mutex_destroy(&p->lock);
    }
    pthread_mutex_unlock(&table_lock);
    return p ? 0 : error;
}
/* `pace`: wait for this port's next period. sceAudioOutOutputs waits once for all its ports. */
static int32_t output_port(int32_t handle, const void *data, int pace) {
    int32_t error=0;
    Port *p=lock_port(handle,&error);
    if (!p) return error;
    size_t samples=(size_t)p->frames*(size_t)p->channels, bytes=samples*(size_t)p->sample_bytes;
    uint64_t period=(uint64_t)p->frames*1000000000u/48000u;
    if (data) {
        /* Apply per-channel volume and map PS4 8ch (L R C LFE SL SR BL BR) to SDL 7.1 order. */
        unsigned char converted[2048*8*4];
        static const int remap[8]={0,1,2,3,6,7,4,5};
        for (size_t f=0;f<(size_t)p->frames;++f) for (int c=0;c<p->channels;++c) {
            int target=p->channels==8 && !p->std_layout ? remap[c] : c;
            size_t from=f*(size_t)p->channels+(size_t)c, to=f*(size_t)p->channels+(size_t)target;
            float gain=(float)p->volume[c]/VOLUME_0DB;
            if (p->is_float) { float v; memcpy(&v,(const char *)data+from*4,4); v*=gain; memcpy(converted+to*4,&v,4); }
            else { int16_t v; memcpy(&v,(const char *)data+from*2,2); v=(int16_t)((float)v*gain); memcpy(converted+to*2,&v,2); }
        }
        if (p->dump) fwrite(converted,1,bytes,p->dump);
        if (p->stats) measure(&p->input,converted,samples,p->is_float);
        size_t out_bytes=bytes;
        if (p->downmix) {
            /* converted is in SDL 7.1 order (FL FR C LFE BL BR SL SR); LFE is dropped. */
            out_bytes=(size_t)p->frames*2*(size_t)p->sample_bytes;
            for (size_t f=0;f<(size_t)p->frames;++f) {
                float s[8], l, r;
                for (int c=0;c<8;++c) {
                    if (p->is_float) memcpy(&s[c],converted+(f*8+(size_t)c)*4,4);
                    else { int16_t v; memcpy(&v,converted+(f*8+(size_t)c)*2,2); s[c]=v/32768.0f; }
                }
                l=s[0]+0.7071f*(s[2]+s[4]+s[6]); r=s[1]+0.7071f*(s[2]+s[5]+s[7]);
                if (p->stats) p->clipped+=(fabsf(l)>1)+(fabsf(r)>1);
                l=l>1 ? 1 : l<-1 ? -1 : l; r=r>1 ? 1 : r<-1 ? -1 : r;
                if (p->is_float) { memcpy(converted+f*8,&l,4); memcpy(converted+f*8+4,&r,4); }
                else { int16_t v[2]={(int16_t)(l*32767.0f),(int16_t)(r*32767.0f)}; memcpy(converted+f*4,v,4); }
            }
        }
        if (p->mono) fold_mono(converted,p->frames,p->is_float);
        if (pace) {
            uint64_t now=now_ns();
            if (!p->next_deadline_ns || now>p->next_deadline_ns+8*period) p->next_deadline_ns=now; /* start or stall: restart cadence */
            else sleep_until(p->next_deadline_ns);
            p->next_deadline_ns+=period;
        }
        int queued=p->stream ? SDL_GetAudioStreamQueued(p->stream) : -1;
        if (p->stream && queued<0) stream_failed(p);
        if (p->stats) {
            measure(&p->output,converted,out_bytes/(size_t)p->sample_bytes,p->is_float);
            uint64_t now=now_ns();
            if (!p->stat_start_ns) { p->stat_start_ns=now; p->stat_min_queued=-1; }
            else if (now-p->stat_last_ns>p->stat_max_gap_ns) p->stat_max_gap_ns=now-p->stat_last_ns;
            p->stat_last_ns=now; ++p->stat_buffers;
            if (p->stream && !p->prime_frames) {
                if (p->stat_min_queued<0 || queued<p->stat_min_queued) p->stat_min_queued=queued;
                if (queued==0) ++p->stat_starved;
            }
            if (now-p->stat_start_ns>=5000000000u) {
                printf("Audio stats port %d: %u buffers/5s (expected %u), max gap %.2f ms, min queued %d bytes, starved %u\n",
                       (int)(p-ports),p->stat_buffers,(unsigned)(5u*48000u/(unsigned)p->frames),p->stat_max_gap_ns/1e6,
                       p->stat_min_queued,p->stat_starved);
                printf("Audio levels port %d: input rms %.6f peak %.6f, output rms %.6f peak %.6f, downmix clipped %u\n",
                       (int)(p-ports),sqrt(p->input.squares/p->input.count),p->input.peak,
                       sqrt(p->output.squares/p->output.count),p->output.peak,p->clipped);
                fflush(stdout);
                p->input=(Levels){0}; p->output=(Levels){0}; p->clipped=0;
                p->stat_start_ns=now; p->stat_max_gap_ns=0; p->stat_starved=0; p->stat_buffers=0; p->stat_min_queued=-1;
            }
        }
        int low=2*(int)out_bytes;
        if (p->stream) {
            /* The device drains the queue in quanta (21 ms on PipeWire), so the level
               is a sawtooth: its minimum over ~32 buffers is what gets controlled. */
            if (queued<(int)out_bytes) {
                static const unsigned char silence[2048*8*4];
                int pad=p->prime_frames ? p->prime_frames*((int)out_bytes/p->frames) : (int)out_bytes;
                if (!SDL_PutAudioStreamData(p->stream,silence,pad)) stream_failed(p);
                queued=low;
            }
            if (p->stream && !SDL_PutAudioStreamData(p->stream,converted,(int)out_bytes)) stream_failed(p);
        }
        if (p->stream && p->prime_frames) {
            if (!SDL_ResumeAudioStreamDevice(p->stream)) stream_failed(p);
            p->prime_frames=0;
        } else if (p->stream) {
            if (!p->window_count || queued<p->window_min) p->window_min=queued;
            if (++p->window_count==32) {
                p->adjust_ns=p->window_min>low+2*(int)out_bytes ? (int64_t)(period/32) : p->window_min<low ? -(int64_t)(period/32) : 0;
                p->window_count=0;
            }
            /* Unpaced ports have no running deadline. Applying a negative
               correction to zero would wrap the timestamp. */
            if (pace) p->next_deadline_ns+=(uint64_t)p->adjust_ns;
        }
        ++buffers_out;
    }
    p->last_output_us=now_ns()/1000;
    pthread_mutex_unlock(&p->lock);
    return data ? (int32_t)samples : 0;
}
static ABI int32_t audio_output(int32_t handle, const void *data) { return output_port(handle,data,1); }
typedef struct { int32_t handle; const void *data; } OutputParam;
static ABI int32_t audio_outputs(const OutputParam *params, uint32_t count) {
    if (!params) return ERR_INVALID_POINTER;
    if (!count || count>PORTS) return ERR_PORT_FULL;
    int32_t result=0;
    /* One period per call for all ports (FMOD feeds main and BGM together): pacing every
       port would halve the rate and starve both. */
    int pace=1;
    for (uint32_t i=0;i<count;++i) {
        result=output_port(params[i].handle,params[i].data,pace);
        if (result<0) return result;
        if (params[i].data) pace=0;
    }
    return result;
}
static ABI int32_t audio_volume(int32_t handle, int32_t flags, const int32_t *volume) {
    int32_t error=0;
    Port *p=lock_port(handle,&error);
    if (!p) return error;
    if (!volume) { pthread_mutex_unlock(&p->lock); return ERR_INVALID_POINTER; }
    for (int c=0;c<8;++c) if (flags & (1<<c)) {
        if (volume[c]<0 || volume[c]>VOLUME_0DB) { pthread_mutex_unlock(&p->lock); return ERR_INVALID_VOLUME; }
    }
    for (int c=0;c<8;++c) if (flags & (1<<c)) {
        p->volume[c]=volume[c];
    }
    pthread_mutex_unlock(&p->lock);
    return 0;
}
static ABI int32_t audio_state(int32_t handle, PortState *state) {
    int32_t error=0;
    Port *p=lock_port(handle,&error);
    if (!p) return error;
    if (!state) { pthread_mutex_unlock(&p->lock); return ERR_INVALID_POINTER; }
    memset(state,0,sizeof(*state));
    switch (p->type) {
    case 2: case 3: state->output=0x40; state->channel=1; break;          /* headphone */
    case 4: state->output=0x04; state->channel=1; state->volume=127; break; /* pad speaker */
    default: state->output=0x01; state->channel=(uint8_t)(p->channels>2 ? 2 : p->channels); break;
    }
    pthread_mutex_unlock(&p->lock);
    return 0;
}
static ABI int32_t audio_last_time(int32_t handle, uint64_t *time) {
    int32_t error=0;
    Port *p=lock_port(handle,&error);
    if (!p) return error;
    if (!time) { pthread_mutex_unlock(&p->lock); return ERR_INVALID_POINTER; }
    *time=p->last_output_us;
    pthread_mutex_unlock(&p->lock);
    return 0;
}

static const RuntimeExport exports[]={
    {"sceAudioOutInit",audio_init}, {"sceAudioOutOpen",audio_open}, {"sceAudioOutClose",audio_close},
    {"sceAudioOutOutput",audio_output}, {"sceAudioOutOutputs",audio_outputs},
    {"sceAudioOutSetVolume",audio_volume}, {"sceAudioOutGetPortState",audio_state},
    {"sceAudioOutGetLastOutputTime",audio_last_time},
};
uintptr_t runtime_audio_resolve(const char *name) { return RUNTIME_LOOKUP(exports,name); }
void runtime_audio_report(void) { printf("Runtime: audio ports opened=%zu, buffers output=%zu\n",ports_opened,buffers_out); }
