#define _GNU_SOURCE
#include <assert.h>
#include <unistd.h>
#include <SDL3/SDL.h>

/* The dummy video driver has no focused mouse. */
static SDL_MouseButtonFlags held;
static SDL_Window *window;
static SDL_Window *mouse_focus(void) { return window; }
static SDL_WindowFlags window_flags(SDL_Window *w) { (void)w; return SDL_WINDOW_INPUT_FOCUS; }
static SDL_MouseButtonFlags mouse_state(float *x,float *y) { (void)x; (void)y; return held; }
#define SDL_GetMouseFocus mouse_focus
#define SDL_GetWindowFlags window_flags
#define SDL_GetMouseState mouse_state
static bool keys[SDL_SCANCODE_COUNT];
static const bool *keyboard_state(int *count) { (void)count; return keys; }
#define SDL_GetKeyboardState keyboard_state
#include "../src/runtime_pad.c"

static int toggle;
int vwgpu_fast_forward_toggle(void) { return toggle; }

static int vibration=1, pulses;
static Uint16 motor_low, motor_high;
int vwgpu_vibration_enabled(void) { return vibration; }
static bool SDLCALL receive_pulse(void *user, Uint16 low, Uint16 high) {
    (void)user;
    ++pulses;
    motor_low=low;
    motor_high=high;
    return true;
}
static int capture, mouse_speed=100;
static char selected_guid[33];
static uint64_t revision;
uint64_t vwgpu_pad_revision(void) { return revision; }
void vwgpu_select_pad(const char *guid, const char *name) {
    ++revision;
    if (guid) assert(strlen(guid)==32 && name && !strcmp(name,"vw test controller"));
    snprintf(selected_guid,sizeof(selected_guid),"%s",guid ? guid : "");
}
int vwgpu_map_mouse_speed(void) { return mouse_speed; }
static VwPadTuning tuning={15,15,0,0,12};
VwPadTuning vwgpu_pad_tuning(void) { return tuning; }
int vwgpu_overlay_captures_input(void) { return capture; }
int vwgpu_setting_text(const char *key, char *out, uint64_t size) { (void)key; (void)out; (void)size; return 0; }
uintptr_t runtime_lookup(const RuntimeExport *table, size_t count, const char *name) {
    (void)table; (void)count; (void)name;
    return 0;
}

static void inject(const char *path, const char *tokens) {
    FILE *f=fopen(path,"w");
    assert(f);
    fputs(tokens,f);
    fclose(f);
    usleep(25000);
}

static void expect_r2(bool pressed) {
    PadData data;
    SDL_UpdateJoysticks();
    SDL_UpdateGamepads();
    assert(pad_read_state(1,&data)==0);
    assert(!!(data.buttons & BTN_R2)==pressed);
    assert(data.r2==(pressed ? 255 : 0));
}

static void test_toggle(SDL_Joystick *joystick, const char *path, const char *recording) {
    runtime_pad_bind(1,7,SDL_SCANCODE_G);
    keys[SDL_SCANCODE_G]=true;
    expect_r2(true);
    keys[SDL_SCANCODE_G]=false;
    expect_r2(false);
    toggle=1;
    keys[SDL_SCANCODE_F]=true;
    expect_r2(false);
    keys[SDL_SCANCODE_F]=false;
    keys[SDL_SCANCODE_G]=true;
    runtime_pad_between_updates();
    expect_r2(true);
    expect_r2(true);
    keys[SDL_SCANCODE_G]=false;
    expect_r2(true);
    runtime_pad_bind(0,7,SDL_GAMEPAD_BUTTON_MISC1);
    assert(SDL_SetJoystickVirtualButton(joystick,SDL_GAMEPAD_BUTTON_MISC1,true));
    expect_r2(false);
    expect_r2(false);
    assert(SDL_SetJoystickVirtualButton(joystick,SDL_GAMEPAD_BUTTON_MISC1,false));
    expect_r2(false);
    assert(SDL_SetJoystickVirtualAxis(joystick,SDL_GAMEPAD_AXIS_RIGHT_TRIGGER,32767));
    expect_r2(true);
    capture=1;
    expect_r2(false);
    capture=0;
    expect_r2(false);
    assert(SDL_SetJoystickVirtualAxis(joystick,SDL_GAMEPAD_AXIS_RIGHT_TRIGGER,-32768));
    expect_r2(false);

    for (int transition=0;transition<4;++transition) {
        keys[SDL_SCANCODE_G]=true;
        expect_r2(true);
        keys[SDL_SCANCODE_G]=false;
        expect_r2(true);
        switch (transition) {
        case 0: ++revision; break;
        case 1: runtime_pad_capture_mouse(); break;
        case 2: assert(pad_close(1)==0 && pad_open(1,0,0,NULL)==1); break;
        case 3: toggle=0; break;
        }
        expect_r2(false);
        toggle=1;
        expect_r2(false);
    }
    inject(path,"r2");
    expect_r2(true);
    inject(path,"");
    expect_r2(false);

    keys[SDL_SCANCODE_G]=true;
    expect_r2(true);
    keys[SDL_SCANCODE_G]=false;
    keys[SDL_SCANCODE_F9]=true;
    expect_r2(true);
    keys[SDL_SCANCODE_F9]=false;
    expect_r2(true);
    keys[SDL_SCANCODE_F9]=true;
    expect_r2(true);
    keys[SDL_SCANCODE_F9]=false;
    toggle=0;
    expect_r2(false);
    toggle=1;
    setenv("VW_PAD_REPLAY",recording,1);
    inject(path,"replay");
    expect_r2(true);
    assert(replay_count==1 && replay[0].r2==255 && (replay[0].buttons & BTN_R2));
    replay_start-=600000;
    expect_r2(false);
    inject(path,"");
    keys[SDL_SCANCODE_G]=true;
    expect_r2(true);
    keys[SDL_SCANCODE_G]=false;
    expect_r2(true); /* Disconnect must clear this latch. */
}

int main(void) {
    char recording[]="/tmp/vw-pad-record-XXXXXX";
    int record_fd=mkstemp(recording);
    assert(record_fd>=0);
    close(record_fd);
    setenv("VW_PAD_RECORD",recording,1);
    char path[]="/tmp/vw-pad-test-XXXXXX";
    int fd=mkstemp(path);
    assert(fd>=0);
    close(fd);
    setenv("VW_PAD_FILE",path,1);
    setenv("SDL_VIDEODRIVER","dummy",1);
    /* Only the virtual test controller is a gamepad, whatever is plugged in. */
    SDL_SetHint(SDL_HINT_GAMECONTROLLER_IGNORE_DEVICES_EXCEPT,"0x1d50/0x6189");
    assert(SDL_Init(SDL_INIT_VIDEO|SDL_INIT_GAMEPAD));
    assert(pad_init()==0 && pad_open(1,0,0,NULL)==1);
    assert(runtime_pad_conflict(0,0,SDL_GAMEPAD_BUTTON_SOUTH)==-1);
    assert(runtime_pad_conflict(0,1,SDL_GAMEPAD_BUTTON_SOUTH)==0);
    assert(runtime_pad_conflict(1,0,SDL_SCANCODE_W)==-2);
    assert(runtime_pad_conflict(1,2,SDL_SCANCODE_SPACE)==0);
    assert(runtime_pad_conflict(1,2,SDL_SCANCODE_F10)==-1);
    PadData data;
    inject(path,"cross l3 touchpad_left");
    assert(pad_read_state(1,&data)==0);
    assert((data.buttons & (BTN_CROSS|BTN_L3|BTN_TOUCHPAD))==(BTN_CROSS|BTN_L3|BTN_TOUCHPAD));
    assert(data.touch_count==1 && data.touches[0].x==480 && data.touches[0].y==471);
    inject(path,"touchpad_right");
    assert(pad_read_state(1,&data)==0 && data.touch_count==1 && data.touches[0].x==1440);
    inject(path,"");
    assert(pad_read_state(1,&data)==0 && data.buttons==0 && data.touch_count==0);

    SDL_VirtualJoystickTouchpadDesc touch={.nfingers=2};
    SDL_VirtualJoystickDesc desc;
    SDL_INIT_INTERFACE(&desc);
    desc.type=SDL_JOYSTICK_TYPE_GAMEPAD;
    desc.naxes=SDL_GAMEPAD_AXIS_COUNT;
    desc.nbuttons=SDL_GAMEPAD_BUTTON_COUNT;
    desc.button_mask=(1u<<SDL_GAMEPAD_BUTTON_COUNT)-1;
    desc.axis_mask=(1u<<SDL_GAMEPAD_AXIS_COUNT)-1;
    desc.name="vw test controller";
    desc.Rumble=receive_pulse;
    desc.vendor_id=0x1d50;
    desc.product_id=0x6189;
    desc.ntouchpads=1;
    desc.touchpads=&touch;
    SDL_JoystickID id=SDL_AttachVirtualJoystick(&desc);
    assert(id!=0);
    SDL_Joystick *joystick=SDL_OpenJoystick(id);
    assert(joystick);
    assert(SDL_SetJoystickVirtualTouchpad(joystick,0,0,true,0.75f,0.5f,1.0f));
    assert(SDL_SetJoystickVirtualTouchpad(joystick,0,1,true,0.25f,1.0f,1.0f));
    assert(SDL_SetJoystickVirtualButton(joystick,SDL_GAMEPAD_BUTTON_TOUCHPAD,true));
    SDL_UpdateJoysticks();
    SDL_UpdateGamepads();
    assert(pad_read_state(1,&data)==0);
    assert(selected_guid[0]);
    SDL_JoystickID other_id=SDL_AttachVirtualJoystick(&desc);
    assert(other_id && other_id!=id);
    assert(runtime_pad_matches(id) && !runtime_pad_matches(other_id) && !runtime_pad_matches(0));
    assert(SDL_DetachVirtualJoystick(other_id));
    assert(runtime_pad_pulse(id,25,32));
    assert(pulses && motor_low==16383 && motor_high==16383);
    assert(!runtime_pad_pulse(id+1,100,32));
    assert(!runtime_pad_pulse(id,101,32) && !runtime_pad_pulse(id,20,251));
    assert(motor_low==16383);
    vibration=0;
    assert(runtime_pad_pulse(0,0,0) && !motor_low && !motor_high);
    assert(!runtime_pad_pulse(id,50,32));
    const uint8_t motors[]={128,255};
    assert(pad_vibration(1,motors)==0 && !motor_low && !motor_high);
    vibration=1;
    assert(pad_vibration(1,motors)==0 && motor_low==32896 && motor_high==65535);
    assert(runtime_pad_pulse(0,0,0));
    assert(gamepad && data.touch_count==2 && (data.buttons & BTN_TOUCHPAD));
    assert(data.touches[0].x==1439 && data.touches[0].y==471 && data.touches[0].id==0);
    assert(data.touches[1].x==480 && data.touches[1].y==942 && data.touches[1].id==1);
    capture=1;
    assert(pad_read_state(1,&data)==0 && data.touch_count==0 && data.buttons==0);
    capture=0;
    assert(SDL_SetJoystickVirtualTouchpad(joystick,0,0,false,0,0,0));
    assert(SDL_SetJoystickVirtualTouchpad(joystick,0,1,false,0,0,0));
    SDL_UpdateJoysticks();
    SDL_UpdateGamepads();
    assert(pad_read_state(1,&data)==0 && data.touch_count==1 && data.touches[0].x==480);

    /* Sticks: a stick resting off centre inside the dead zone reads centred (issue #28); past it
     * the travel is rescaled, so a full push still reaches the edge. */
    uint8_t x, y;
    stick(3500,-2500,15,0,&x,&y);
    assert(x==128 && y==128);
    stick(32767,0,15,0,&x,&y);
    assert(x==255 && y==128);
    stick(-32768,0,15,0,&x,&y);
    assert(x==0 && y==128);
    stick(0,-6500,15,0,&x,&y);
    assert(x==128 && y==120);
    stick(4000,-3000,0,0,&x,&y);
    assert(x==143 && y==116);
    assert(SDL_SetJoystickVirtualAxis(joystick,SDL_GAMEPAD_AXIS_LEFTX,3000));
    assert(SDL_SetJoystickVirtualAxis(joystick,SDL_GAMEPAD_AXIS_RIGHTY,32767));
    SDL_UpdateJoysticks();
    SDL_UpdateGamepads();
    assert(pad_read_state(1,&data)==0 && data.left_x==128 && data.left_y==128 && data.right_y==255);
    tuning.left_zone=0;
    assert(pad_read_state(1,&data)==0 && data.left_x>128);
    tuning.left_zone=15;
    assert(SDL_SetJoystickVirtualButton(joystick,SDL_GAMEPAD_BUTTON_TOUCHPAD,false));
    SDL_UpdateJoysticks();
    SDL_UpdateGamepads();
    assert(pad_read_state(1,&data)==0 && !data.buttons);
    assert(SDL_SetJoystickVirtualAxis(joystick,SDL_GAMEPAD_AXIS_RIGHTY,3000));
    assert(SDL_SetJoystickVirtualAxis(joystick,SDL_GAMEPAD_AXIS_LEFT_TRIGGER,8192));
    SDL_UpdateJoysticks();
    SDL_UpdateGamepads();
    tuning.right_zone=0;
    assert(pad_read_state(1,&data)==0 && data.left_x==128 && data.right_y>128);
    assert(data.l2==255 && (data.buttons & BTN_L2));
    tuning.trigger_threshold=90;
    assert(pad_read_state(1,&data)==0 && data.l2>30 && data.l2<200 && !(data.buttons & BTN_L2));
    for (int curve=-100;curve<=100;curve+=25) {
        int last=128;
        for (int raw=0;raw<=32767;raw+=37) {
            stick(raw,0,15,curve,&x,&y);
            assert(x>=last && y==128);
            last=x;
        }
        stick(32767,0,15,curve,&x,&y);
        assert(x==255 && y==128);
    }
    stick(16384,0,0,-100,&x,&y);
    assert(x==159);
    stick(16384,0,0,100,&x,&y);
    assert(x==223);
    test_toggle(joystick,path,recording);
    SDL_CloseJoystick(joystick);
    char original_guid[33];
    memcpy(original_guid,selected_guid,sizeof(original_guid));
    assert(SDL_DetachVirtualJoystick(id));
    assert(!runtime_pad_matches(id));
    assert(!current_gamepad() && !selected_guid[0]);
    expect_r2(false);
    toggle=0;
    assert(!runtime_pad_pulse(id,25,32));
    id=SDL_AttachVirtualJoystick(&desc);
    assert(id!=0 && current_gamepad() && !strcmp(original_guid,selected_guid));
    assert(SDL_DetachVirtualJoystick(id));
    assert(!runtime_pad_matches(id));
    assert(!current_gamepad() && !selected_guid[0]);
    /* Scripted mouse motion arrives once, in window points, with the scripted window's size; a
     * nudge tilts the left stick toward the motion for two reads, then lets go. */
    float dx, dy;
    int window_w, window_h;
    inject(path,"mouse=12,-3");
    runtime_mouse_take(&dx,&dy,&window_w,&window_h);
    assert(dx==12.0f && dy==-3.0f && window_w==1381 && window_h==776);
    runtime_mouse_take(&dx,&dy,&window_w,&window_h);
    assert(dx==0.0f && dy==0.0f);
    inject(path,"");
    mouse_speed=50;
    inject(path,"mouse=14,-6");
    runtime_mouse_take(&dx,&dy,&window_w,&window_h);
    assert(dx==7 && dy==-3);
    mouse_speed=300;
    inject(path,"mouse=8,-4");
    runtime_mouse_take(&dx,&dy,&window_w,&window_h);
    assert(dx==24 && dy==-12);
    mouse_speed=0;
    inject(path,"mouse=18,5");
    runtime_mouse_take(&dx,&dy,&window_w,&window_h);
    assert(dx==0 && dy==0);
    window=SDL_CreateWindow("pad test",1381,776,SDL_WINDOW_HIDDEN);
    assert(window);
    assert(pad_read_state(1,&data)==0 && !data.buttons); /* regain focus */
    for (int right=0; right<2; ++right) {
        const SDL_MouseButtonFlags mask=right ? SDL_BUTTON_RMASK : SDL_BUTTON_LMASK;
        const uint32_t button=right ? BTN_CIRCLE : BTN_CROSS;
        held=mask;
        runtime_pad_between_updates(); /* queue a click before opening */
        capture=1;
        runtime_pad_capture_mouse(); /* close without any pad poll */
        capture=0;
        runtime_pad_between_updates();
        assert(pad_read_state(1,&data)==0 && !data.buttons);
        held=0;
        runtime_pad_mouse_release(mask); /* release and click between polls */
        held=mask;
        assert(pad_read_state(1,&data)==0 && data.buttons==button);
        capture=1;
        assert(pad_read_state(1,&data)==0 && !data.buttons);
        capture=0;
        assert(pad_read_state(1,&data)==0 && !data.buttons);
        held=0;
        assert(pad_read_state(1,&data)==0 && !data.buttons);
        capture=1;
        runtime_pad_capture_mouse();
        capture=0;
        held=mask;
        assert(pad_read_state(1,&data)==0 && data.buttons==button);
        held=0;
        assert(pad_read_state(1,&data)==0 && !data.buttons);
    }
    mouse_speed=100;
    runtime_mouse_take(&dx,&dy,&window_w,&window_h);
    assert(dx==0 && dy==0);
    runtime_mouse_nudge(1.0f,0.0f);
    assert(pad_read_state(1,&data)==0 && data.left_x==188 && data.left_y==128);
    assert(pad_read_state(1,&data)==0 && data.left_x==188);
    assert(pad_read_state(1,&data)==0 && data.left_x==128);
    SDL_DestroyWindow(window);
    SDL_Quit();
    unlink(path);
    unlink(recording);
    puts("PASS: pad ABI, R2 toggle, recording and replay, debug camera chord, left/right clicks, SDL touch coordinates, overlay capture, scripted mouse, stick nudge");
}
