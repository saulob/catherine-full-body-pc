#include "cfb_keys.h"

#include "cfb_keyboard_player.h"
#include "cfb_pad_assign.h"

#include <SDL3/SDL.h>
#include <string.h>

const CfbKeyInfo cfb_key_actions[CFB_KEY_COUNT] = {
    {"key_left_stick_up", "Left stick up", SDL_SCANCODE_W},
    {"key_left_stick_down", "Left stick down", SDL_SCANCODE_S},
    {"key_left_stick_left", "Left stick left", SDL_SCANCODE_A},
    {"key_left_stick_right", "Left stick right", SDL_SCANCODE_D},
    {"key_right_stick_up", "Right stick up", SDL_SCANCODE_UP},
    {"key_right_stick_down", "Right stick down", SDL_SCANCODE_DOWN},
    {"key_right_stick_left", "Right stick left", SDL_SCANCODE_LEFT},
    {"key_right_stick_right", "Right stick right", SDL_SCANCODE_RIGHT},
    {"key_cross", "Cross (A)", SDL_SCANCODE_SPACE},
    {"key_circle", "Circle (B)", SDL_SCANCODE_LSHIFT},
    {"key_square", "Square (X)", SDL_SCANCODE_E},
    {"key_triangle", "Triangle (Y)", SDL_SCANCODE_Q},
    {"key_l1", "L1", SDL_SCANCODE_1},
    {"key_r1", "R1", SDL_SCANCODE_3},
    {"key_l2", "L2", SDL_SCANCODE_R},
    {"key_r2", "R2", SDL_SCANCODE_F},
    {"key_l3", "L3", SDL_SCANCODE_Z},
    {"key_r3", "R3", SDL_SCANCODE_C},
    {"key_dpad_up", "D-pad up", SDL_SCANCODE_I},
    {"key_dpad_down", "D-pad down", SDL_SCANCODE_K},
    {"key_dpad_left", "D-pad left", SDL_SCANCODE_J},
    {"key_dpad_right", "D-pad right", SDL_SCANCODE_L},
    {"key_options", "Options (Start)", SDL_SCANCODE_RETURN},
    {"key_touchpad_left", "Touchpad left (Back)", SDL_SCANCODE_TAB},
    {"key_touchpad_right", "Touchpad right", SDL_SCANCODE_BACKSPACE},
    {"hotkey_window_mode", "Window mode", SDL_SCANCODE_F11},
};

static const struct { const char *name; int scancode; } aliases[] = {
    {"space", SDL_SCANCODE_SPACE}, {"enter", SDL_SCANCODE_RETURN}, {"tab", SDL_SCANCODE_TAB},
    {"backspace", SDL_SCANCODE_BACKSPACE}, {"delete", SDL_SCANCODE_DELETE}, {"insert", SDL_SCANCODE_INSERT},
    {"home", SDL_SCANCODE_HOME}, {"end", SDL_SCANCODE_END},
    {"pgup", SDL_SCANCODE_PAGEUP}, {"pgdown", SDL_SCANCODE_PAGEDOWN},
    {"up", SDL_SCANCODE_UP}, {"down", SDL_SCANCODE_DOWN}, {"left", SDL_SCANCODE_LEFT}, {"right", SDL_SCANCODE_RIGHT},
    {"lshift", SDL_SCANCODE_LSHIFT}, {"rshift", SDL_SCANCODE_RSHIFT},
    {"lctrl", SDL_SCANCODE_LCTRL}, {"rctrl", SDL_SCANCODE_RCTRL},
    {"lalt", SDL_SCANCODE_LALT}, {"ralt", SDL_SCANCODE_RALT},
    {"kp0", SDL_SCANCODE_KP_0}, {"kp1", SDL_SCANCODE_KP_1}, {"kp2", SDL_SCANCODE_KP_2}, {"kp3", SDL_SCANCODE_KP_3},
    {"kp4", SDL_SCANCODE_KP_4}, {"kp5", SDL_SCANCODE_KP_5}, {"kp6", SDL_SCANCODE_KP_6}, {"kp7", SDL_SCANCODE_KP_7},
    {"kp8", SDL_SCANCODE_KP_8}, {"kp9", SDL_SCANCODE_KP_9}, {"kpperiod", SDL_SCANCODE_KP_PERIOD},
    {"kpslash", SDL_SCANCODE_KP_DIVIDE}, {"kpasterisk", SDL_SCANCODE_KP_MULTIPLY},
    {"kpminus", SDL_SCANCODE_KP_MINUS}, {"kpplus", SDL_SCANCODE_KP_PLUS}, {"kpenter", SDL_SCANCODE_KP_ENTER},
};

int cfb_key_bindable(int scancode) {
    if (scancode <= SDL_SCANCODE_UNKNOWN || scancode >= SDL_SCANCODE_COUNT || scancode == SDL_SCANCODE_ESCAPE) return 0;
    const char *name = SDL_GetScancodeName((SDL_Scancode)scancode);
    return name && *name;
}

int cfb_key_from_name(const char *name) {
    if (!name || !*name) return 0;
    int scancode=SDL_SCANCODE_UNKNOWN;
    for (size_t i=0;i<sizeof(aliases)/sizeof(*aliases);++i) if (!SDL_strcasecmp(name,aliases[i].name)) scancode=aliases[i].scancode;
    if (!scancode) scancode=(int)SDL_GetScancodeFromName(name);
    return cfb_key_bindable(scancode) ? scancode : 0;
}

const char *cfb_key_name(int scancode, char *buffer, size_t size) {
    if (size) buffer[0]=0;
    if (!cfb_key_bindable(scancode) || !size) return buffer;
    for (size_t i=0;i<sizeof(aliases)/sizeof(*aliases);++i) {
        if (aliases[i].scancode==scancode) { SDL_strlcpy(buffer,aliases[i].name,size); return buffer; }
    }
    SDL_strlcpy(buffer,SDL_GetScancodeName((SDL_Scancode)scancode),size);
    for (char *c=buffer;*c;++c) if (*c>='A' && *c<='Z') *c=(char)(*c-'A'+'a');
    return buffer;
}

void cfb_keys_defaults(CfbKeyMap *map) {
    for (int i=0;i<CFB_KEY_COUNT;++i) map->scancode[i]=cfb_key_actions[i].default_scancode;
}

int cfb_keys_apply(CfbKeyMap *map, const char *ini_key, const char *value) {
    for (int i=0;i<CFB_KEY_COUNT;++i) {
        if (strcmp(ini_key,cfb_key_actions[i].ini_key)) continue;
        const int scancode=cfb_key_from_name(value);
        if (!scancode) return 0;
        map->scancode[i]=scancode;
        return 1;
    }
    return 0;
}

static char *trim(char *text) {
    while (*text==' ' || *text=='\t') ++text;
    char *end=text+strlen(text);
    while (end>text && (end[-1]==' ' || end[-1]=='\t' || end[-1]=='\r')) *--end=0;
    return text;
}

static void apply_key_entry(const char *key, const char *value, void *map) {
    cfb_keys_apply((CfbKeyMap *)map,key,value);
}

void cfb_keys_load(const char *path, CfbKeyMap *map) {
    cfb_keys_defaults(map);
    cfb_ini_read(path,apply_key_entry,map);
}

void cfb_ini_read(const char *path, void (*entry)(const char *key, const char *value, void *context), void *context) {
    size_t size=0;
    char *text=path && *path ? (char *)SDL_LoadFile(path,&size) : NULL;
    if (!text) return;
    char *line=text;
    while (line && *line) {
        char *next=strchr(line,'\n');
        if (next) *next++=0;
        char *eq=strchr(line,'=');
        if (eq && *trim(line)!='#') {
            *eq=0;
            char *value=trim(eq+1);
            char *comment=strstr(value," #");
            if (comment) *comment=0;
            entry(trim(line),trim(value),context);
        }
        line=next;
    }
    SDL_free(text);
}

const char *const cfb_nintendo_controls_key = "nintendo_controls";

static void apply_nintendo_line(const char *key, const char *value, void *user) {
    if (strcmp(key,cfb_nintendo_controls_key)) return;
    if (!strcmp(value,"1") || !strcmp(value,"on") || !strcmp(value,"yes") || !strcmp(value,"true")) *(int *)user=1;
    else if (!strcmp(value,"0") || !strcmp(value,"off") || !strcmp(value,"no") || !strcmp(value,"false")) *(int *)user=0;
}

int cfb_nintendo_controls_load(const char *path) {
    int enabled=0;
    cfb_ini_read(path,apply_nintendo_line,&enabled);
    return enabled;
}

static void apply_keyboard_player_line(const char *key, const char *value, void *user) {
    if (strcmp(key,cfb_keyboard_player_key)) return;
    const int setting=cfb_keyboard_player_from_name(value);
    if (setting>=0) *(int *)user=setting;
}

int cfb_keyboard_player_load(const char *path) {
    int setting=CFB_KEYBOARD_PLAYER_1;
    cfb_ini_read(path,apply_keyboard_player_line,&setting);
    return setting;
}

static void apply_pad_assign_line(const char *key, const char *value, void *user) {
    if (!strcmp(key,cfb_pad_assign_key)) cfb_pad_assign_parse(value,(CfbPadRequests *)user);
}

void cfb_pad_assign_load(const char *path, CfbPadRequests *out) {
    memset(out,0,sizeof(*out));
    cfb_ini_read(path,apply_pad_assign_line,out);
}
