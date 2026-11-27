#include "cfb_pad_bindings.h"
#include "cfb_keys.h"

#include <SDL3/SDL.h>
#include <stdio.h>
#include <string.h>

/* The runtime's built-in layout (src/runtime_pad.c): Xbox positions to PS4 buttons. */
const CfbPadInfo cfb_pad_actions[CFB_PAD_COUNT] = {
    {"pad_cross", "Cross", "cross", SDL_GAMEPAD_BUTTON_SOUTH},
    {"pad_circle", "Circle", "circle", SDL_GAMEPAD_BUTTON_EAST},
    {"pad_square", "Square", "square", SDL_GAMEPAD_BUTTON_WEST},
    {"pad_triangle", "Triangle", "triangle", SDL_GAMEPAD_BUTTON_NORTH},
    {"pad_l1", "L1", "l1", SDL_GAMEPAD_BUTTON_LEFT_SHOULDER},
    {"pad_r1", "R1", "r1", SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER},
    {"pad_l2", "L2", "l2", CFB_PAD_SOURCE_LEFT_TRIGGER},
    {"pad_r2", "R2", "r2", CFB_PAD_SOURCE_RIGHT_TRIGGER},
    {"pad_l3", "L3 (left stick click)", "l3", SDL_GAMEPAD_BUTTON_LEFT_STICK},
    {"pad_r3", "R3 (right stick click)", "r3", SDL_GAMEPAD_BUTTON_RIGHT_STICK},
    {"pad_options", "Options", "options", SDL_GAMEPAD_BUTTON_START},
    {"pad_touchpad", "Touchpad", "touchpad", SDL_GAMEPAD_BUTTON_BACK},
    {"pad_dpad_up", "D-pad up", "up", SDL_GAMEPAD_BUTTON_DPAD_UP},
    {"pad_dpad_down", "D-pad down", "down", SDL_GAMEPAD_BUTTON_DPAD_DOWN},
    {"pad_dpad_left", "D-pad left", "left", SDL_GAMEPAD_BUTTON_DPAD_LEFT},
    {"pad_dpad_right", "D-pad right", "right", SDL_GAMEPAD_BUTTON_DPAD_RIGHT},
};

void cfb_pad_bindings_defaults(CfbPadBindings *bindings) {
    for (int i=0;i<CFB_PAD_COUNT;++i) bindings->source[i]=cfb_pad_actions[i].default_source;
}

int cfb_pad_source_bindable(int source) {
    return source>SDL_GAMEPAD_BUTTON_INVALID && source<SDL_GAMEPAD_BUTTON_COUNT && source!=SDL_GAMEPAD_BUTTON_GUIDE;
}

int cfb_pad_source_from_name(const char *name) {
    if (!name || !*name || strlen(name)>31) return CFB_PAD_SOURCE_NONE;
    char lower[32];
    size_t n=0;
    for (;name[n];++n) lower[n]=(char)(name[n]>='A' && name[n]<='Z' ? name[n]-'A'+'a' : name[n]);
    lower[n]=0;
    if (!strcmp(lower,SDL_GetGamepadStringForAxis(SDL_GAMEPAD_AXIS_LEFT_TRIGGER))) return CFB_PAD_SOURCE_LEFT_TRIGGER;
    if (!strcmp(lower,SDL_GetGamepadStringForAxis(SDL_GAMEPAD_AXIS_RIGHT_TRIGGER))) return CFB_PAD_SOURCE_RIGHT_TRIGGER;
    const int button=(int)SDL_GetGamepadButtonFromString(lower);
    return cfb_pad_source_bindable(button) ? button : CFB_PAD_SOURCE_NONE;
}

const char *cfb_pad_source_name(int source) {
    const char *name=NULL;
    if (source==CFB_PAD_SOURCE_LEFT_TRIGGER) name=SDL_GetGamepadStringForAxis(SDL_GAMEPAD_AXIS_LEFT_TRIGGER);
    else if (source==CFB_PAD_SOURCE_RIGHT_TRIGGER) name=SDL_GetGamepadStringForAxis(SDL_GAMEPAD_AXIS_RIGHT_TRIGGER);
    else if (cfb_pad_source_bindable(source)) name=SDL_GetGamepadStringForButton((SDL_GamepadButton)source);
    return name ? name : "";
}

int cfb_pad_source_allowed(CfbPadAction action, int source) {
    if ((int)action<0 || action>=CFB_PAD_COUNT) return 0;
    return cfb_pad_source_bindable(source) || (source!=CFB_PAD_SOURCE_NONE && source==cfb_pad_actions[action].default_source);
}

int cfb_pad_bindings_apply(CfbPadBindings *bindings, const char *ini_key, const char *value) {
    for (int i=0;i<CFB_PAD_COUNT;++i) {
        if (strcmp(ini_key,cfb_pad_actions[i].ini_key)) continue;
        const int source=cfb_pad_source_from_name(value);
        if (!cfb_pad_source_allowed((CfbPadAction)i,source)) return 0;
        bindings->source[i]=source;
        return 1;
    }
    return 0;
}

static void apply_binding_entry(const char *key, const char *value, void *bindings) {
    cfb_pad_bindings_apply((CfbPadBindings *)bindings,key,value);
}

void cfb_pad_bindings_load(const char *path, CfbPadBindings *bindings) {
    cfb_pad_bindings_defaults(bindings);
    cfb_ini_read(path,apply_binding_entry,bindings);
}

int cfb_pad_bindings_spec(const CfbPadBindings *bindings, char *out, size_t size) {
    if (!size) return 0;
    out[0]=0;
    int entries=0;
    size_t used=0;
    for (int i=0;i<CFB_PAD_COUNT;++i) {
        const int source=bindings->source[i];
        if (source==cfb_pad_actions[i].default_source || !cfb_pad_source_bindable(source)) continue;
        const int written=snprintf(out+used,size-used,"%s%s=%s",entries ? "," : "",cfb_pad_actions[i].name,
                                   cfb_pad_source_name(source));
        if (written<0 || (size_t)written>=size-used) {
            out[used]=0;
            break;
        }
        used+=(size_t)written;
        ++entries;
    }
    return entries;
}

int cfb_pad_source_users(const CfbPadBindings *bindings, int source) {
    int users=0;
    for (int i=0;i<CFB_PAD_COUNT;++i) users+=bindings->source[i]==source;
    return users;
}
