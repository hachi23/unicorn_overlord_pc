// SPDX-License-Identifier: GPL-2.0-or-later
// Loaded into the Tk process after Panel initializes SDL.
#include <SDL3/SDL.h>

static SDL_JoystickID id;
static SDL_Joystick *stick;

SDL_JoystickID attach_pad(void)
{
    SDL_VirtualJoystickDesc desc;
    SDL_INIT_INTERFACE(&desc);
    desc.name = "Launcher smoke";
    desc.type = SDL_JOYSTICK_TYPE_GAMEPAD;
    desc.nbuttons = SDL_GAMEPAD_BUTTON_COUNT;
    desc.naxes = SDL_GAMEPAD_AXIS_COUNT;
    id = SDL_AttachVirtualJoystick(&desc);
    if (id)
        stick = SDL_OpenJoystick(id);
    return stick ? id : 0;
}

bool set_button(int button, bool down)
{
    return SDL_SetJoystickVirtualButton(stick, button, down);
}

bool detach_pad(void)
{
    if (stick)
        SDL_CloseJoystick(stick);
    stick = NULL;
    return !id || SDL_DetachVirtualJoystick(id);
}
