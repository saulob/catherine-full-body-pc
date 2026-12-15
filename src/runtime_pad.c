/* libScePad on up to four SDL3 gamepads (pad handle N is player N), with a keyboard fallback for
 * player 1. SDL events are pumped by the window thread (gpu/shim/window.cpp); here state is only sampled.
 *
 * Keyboard layout: cfb_keys.c holds the defaults; the launcher's bindings in cfb.ini and then CFB_KEY_MAP
 * (see apply_button_map) change them. */
#define _GNU_SOURCE
#include "runtime.h"
#include "cfbgpu.h"
#include "cfb_keys.h"
#include "cfb_keyboard_player.h"
#include "cfb_pad_assign.h"
#include "cfb_pad_axes.h"
#include "cfb_pad_bindings.h"
#include "cfb_pad_buttons.h"
#include "cfb_pad_face.h"
#include "cfb_pad_mapping.h"
#include "cfb_pad_owner.h"
#include "cfb_sdl_compat.h"
#include "interface_probe.h"
#include <stdio.h>
#include <stdlib.h>
#include <math.h>
#include <string.h>
#include <stdatomic.h>
#include <pthread.h>
#include <time.h>
#include <SDL3/SDL.h>
#include <sys/stat.h>

#define ERR_INVALID_ARG ((int32_t)0x80920001)
#define ERR_INVALID_HANDLE ((int32_t)0x80920003)
#define ERR_ALREADY_OPENED ((int32_t)0x80920004)
#define ERR_NOT_INITIALIZED ((int32_t)0x80920005)
#define ERR_NO_HANDLE ((int32_t)0x80920008)
#define ERR_USER_NOT_LOGIN ((int32_t)0x809b0081)
#define MAX_PADS 4

typedef struct { uint16_t x, y; uint8_t id, reserve[3]; } PadTouch;
typedef struct {
    uint32_t buttons;
    uint8_t left_x, left_y, right_x, right_y;
    uint8_t l2, r2, analog_padding[2];
    float orientation[4], acceleration[3], angular_velocity[3];
    uint8_t touch_count, touch_reserve[3];
    uint32_t touch_held_time;
    PadTouch touches[2];
    uint8_t connected, pad0[3];
    uint64_t timestamp;
    uint8_t extension[16];
    uint8_t connected_count, reserve[2], unique_length, unique[12];
} PadData;
typedef struct {
    float pixel_density; uint16_t resolution_x, resolution_y;
    uint8_t dead_zone_left, dead_zone_right, connection_type, connected_count;
    uint8_t connected, pad[3];
    int32_t device_class;
    uint8_t reserve[8];
} ControllerInfo;
_Static_assert(sizeof(PadData)==120,"OrbisPadData layout");
_Static_assert(sizeof(PadTouch)==8,"OrbisPadTouch layout");
_Static_assert(__builtin_offsetof(PadData,touches)==60,"OrbisPadData touch offset");
_Static_assert(__builtin_offsetof(PadData,timestamp)==80,"OrbisPadData timestamp offset");
_Static_assert(sizeof(ControllerInfo)==28,"OrbisPadControllerInformation layout");

static pthread_mutex_t lock=PTHREAD_MUTEX_INITIALIZER;
static int initialized, sdl_ready;
static size_t reads;
typedef struct {
    bool opened;
    int32_t user;
    SDL_Gamepad *gamepad;
    uint8_t connected_count;
    int hold_after_capture;
} PadSlot;
static PadSlot slots[MAX_PADS]; /* slots[N-1]: player N, pad handle N */

static uint64_t now_us(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC,&t); return (uint64_t)t.tv_sec*1000000u+(uint64_t)t.tv_nsec/1000u; }
static void (*log_sink)(const char *line);
void runtime_pad_set_log_sink(void (*sink)(const char *line)) { log_sink=sink; }
static void pad_log(const char *line) {
    printf("%s\n",line);
    if (log_sink) log_sink(line);
}
static uint16_t touch_axis(float v, int max) {
    return (uint16_t)(v<=0.0f ? 0 : v>=1.0f ? max : (int)(v*max+0.5f));
}
static void touch_click(PadData *d, int right) {
    d->buttons|=BTN_TOUCHPAD;
    d->touch_count=1;
    d->touches[0]=(PadTouch){.x=right ? 1440 : 480,.y=471,.id=0};
}

static CfbPadOwners owners;
static int owners_ready;
static int keyboard_slot;      /* the slot the keyboard plays, -1 when Keyboard Player is Disabled; set once with `owners` */
static int nintendo_controls;  /* Nintendo Controls, read once with `owners` */
static CfbPadRequests requests; /* the player each controller model was assigned in the launcher; set once with `owners` */
static CfbPadTelemetry *telemetry;
static int free_slot(void) { return cfb_pad_owners_free_slot(&owners); }

/* Never logged: the path can carry a device serial on some platforms. */
static uint64_t device_identity(SDL_JoystickID id) {
    uint64_t hash=1469598103934665603ull;
    const SDL_GUID guid=SDL_GetGamepadGUIDForID(id);
    for (size_t i=0;i<sizeof(guid.data);++i) hash=(hash^guid.data[i])*1099511628211ull;
    const char *path=SDL_GetGamepadPathForID(id);
    for (; path && *path; ++path) hash=(hash^(uint8_t)*path)*1099511628211ull;
    hash=(hash^(uint32_t)(SDL_GetGamepadPlayerIndexForID(id)+1))*1099511628211ull;
    return hash ? hash : 1;
}
static uint64_t model_key(SDL_JoystickID id) {
    const SDL_GUID guid=SDL_GetGamepadGUIDForID(id);
    return cfb_pad_assign_key_from_guid(guid.data,sizeof(guid.data));
}
static bool steam_virtual(uint16_t vendor, uint16_t product) { return vendor==0x28de && product==0x11ff; }
static char keys_file[4200];
/* The player's own mappings, added to SDL's. SDL_GAMECONTROLLERCONFIG, read by SDL at init, keeps priority over them. */
static void load_user_gamepad_mappings(void) {
    char path[4300], line[4500];
    if (!cfb_gamepad_db_path(keys_file,path,sizeof(path)) || !SDL_GetPathInfo(path,NULL)) return;
    const int added=SDL_AddGamepadMappingsFromFile(path);
    if (added<0) snprintf(line,sizeof(line),"Runtime: gamepad mappings not read from %s: %s",path,SDL_GetError());
    else snprintf(line,sizeof(line),"Runtime: %d gamepad mappings read from %s",added,path);
    pad_log(line);
}
/* SDL offers a joystick as a gamepad only with a mapping: says once per execution which devices have none. */
static void log_unmapped_joysticks(void) {
    static CfbUnmappedSeen seen;
    int count=0;
    SDL_JoystickID *ids=SDL_GetJoysticks(&count);
    for (int j=0;ids && j<count;++j) {
        if (SDL_IsGamepad(ids[j])) continue;
        char guid[33], line[400];
        SDL_GUIDToString(SDL_GetJoystickGUIDForID(ids[j]),guid,sizeof(guid));
        if (!cfb_unmapped_first_sight(&seen,guid)) continue;
        char *mapping=SDL_GetGamepadMappingForID(ids[j]);
        const CfbJoystickIdentity identity={SDL_GetJoystickNameForID(ids[j]),guid,SDL_GetJoystickVendorForID(ids[j]),
                                            SDL_GetJoystickProductForID(ids[j]),SDL_IsJoystickVirtual(ids[j]),mapping!=NULL};
        SDL_free(mapping);
        cfb_unmapped_line(&identity,line,sizeof(line));
        pad_log(line);
    }
    SDL_free(ids);
}
static const char *gamepad_type_name(SDL_GamepadType type) {
    switch (type) {
    case SDL_GAMEPAD_TYPE_XBOX360: return "xbox360";
    case SDL_GAMEPAD_TYPE_XBOXONE: return "xboxone";
    case SDL_GAMEPAD_TYPE_PS3: return "ps3";
    case SDL_GAMEPAD_TYPE_PS4: return "ps4";
    case SDL_GAMEPAD_TYPE_PS5: return "ps5";
    case SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_PRO: return "switch-pro";
    case SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_LEFT:
    case SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_RIGHT:
    case SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_PAIR: return "switch-joycon";
    case SDL_GAMEPAD_TYPE_STANDARD: return "standard";
    default: return "unknown";
    }
}
static void release_gamepad(int slot) {
    SDL_CloseGamepad(slots[slot].gamepad);
    slots[slot].gamepad=NULL;
    cfb_pad_owners_release(&owners,slot);
}
/* One line per change of the arrangement: the model, how SDL typed and connected it, and why it has this player. */
static void assignment_note(const CfbPadAssignment *a, char *text, size_t size) {
    text[0]=0;
    if (a->displaced) snprintf(text,size,", Controller Assignment: moved off Player %d for the controller assigned to it",a->conflict_slot+1);
    else if (a->reason==CFB_PAD_ASSIGN_REQUESTED) snprintf(text,size,", Controller Assignment: Player %d",a->requested);
    else if (a->requested && a->conflict_slot>=0)
        snprintf(text,size,", Controller Assignment: Player %d is kept by gamepad %d, using Player %d",a->requested,a->conflict_slot+1,a->slot+1);
    else if (a->reason==CFB_PAD_ASSIGN_RECLAIM) snprintf(text,size,", reconnected");
    else snprintf(text,size,", Auto");
}
static void open_assigned(const CfbPadAssignment *a) {
    SDL_Gamepad *g=SDL_OpenGamepad(a->device.instance);
    if (!g) {
        cfb_pad_owners_release(&owners,a->slot);
        return;
    }
    const int slot=a->slot;
    slots[slot].gamepad=g;
    ++slots[slot].connected_count;
    const unsigned vendor=SDL_GetGamepadVendor(g), product=SDL_GetGamepadProduct(g);
    const SDL_JoystickConnectionState state=SDL_GetGamepadConnectionState(g);
    char guid[33], note[160], line[512];
    SDL_GUIDToString(SDL_GetGamepadGUIDForID(a->device.instance),guid,sizeof(guid));
    assignment_note(a,note,sizeof(note));
    snprintf(line,sizeof(line),"Runtime: gamepad %d connected: %s (%04x:%04x, type %s, guid %s, model %016llx%s%s%s)%s",slot+1,
             SDL_GetGamepadName(g),vendor,product,gamepad_type_name(SDL_GetGamepadType(g)),guid,
             (unsigned long long)model_key(a->device.instance),
             state==SDL_JOYSTICK_CONNECTION_WIRED ? ", wired" : state==SDL_JOYSTICK_CONNECTION_WIRELESS ? ", wireless" : "",
             SDL_IsJoystickVirtual(a->device.instance) ? ", virtual device" : "",
             steam_virtual(vendor,product) ? ", Steam Input virtual gamepad" : "",note);
    pad_log(line);
    char lines[CFB_PAD_EVENT_COUNT][CFB_PAD_TELEMETRY_LINE];
    if (telemetry) {
        const size_t due=cfb_pad_telemetry_lines(telemetry,a,lines);
        for (size_t i=0;i<due;++i) pad_log(lines[i]);
    }
    runtime_user_login(slot+1);
}
static void init_owners(void) {
    if (owners_ready) return;
    owners_ready=1;
    cfb_pad_owners_init(&owners);
    cfb_pad_owners_limit(&owners,CFB_LOCAL_PLAYERS);
    telemetry=cfb_pad_telemetry_new();
    const int setting=cfb_keyboard_player_load(keys_file);
    keyboard_slot=cfb_keyboard_player_slot(setting);
    cfb_pad_owners_reserve(&owners,cfb_keyboard_player_reserved_slot(setting));
    cfb_pad_assign_load(keys_file,&requests);
    nintendo_controls=cfb_nintendo_controls_load(keys_file);
    if (keyboard_slot>0) runtime_user_login(keyboard_slot+1);
    char line[200];
    snprintf(line,sizeof(line),"Runtime: Keyboard Player: %s, Nintendo Controls: %s, Controller Assignment: %d saved",
             cfb_keyboard_player_name(setting),nintendo_controls ? "on" : "off",(int)requests.count);
    pad_log(line);
}
/* Says once per connection what a controller that gets no player was left out for. */
static void note_left_out(SDL_JoystickID id, const char *reason) {
    static uint64_t noted[32];
    static size_t next;
    const uint64_t mark=(uint64_t)id<<1|(reason[0]=='d');
    for (size_t i=0;i<sizeof(noted)/sizeof(*noted);++i) if (noted[i]==mark) return;
    noted[next++%(sizeof(noted)/sizeof(*noted))]=mark;
    const char *name=SDL_GetGamepadNameForID(id);
    char line[300];
    snprintf(line,sizeof(line),"Runtime: controller %s: %s (%04x:%04x, model %016llx)",reason,name ? name : "unknown",
             SDL_GetGamepadVendorForID(id),SDL_GetGamepadProductForID(id),(unsigned long long)model_key(id));
    pad_log(line);
}
/* Called under lock. Ownership rules: cfb_pad_owner.h. A disconnected gamepad frees its slot, but the player stays
 * logged in, as on the PS4. */
static void refresh_gamepads(void) {
    init_owners();
    if (!sdl_ready) {
        if (!SDL_WasInit(SDL_INIT_GAMEPAD)) cfb_prepare_sdl_gamepad();
        sdl_ready = SDL_WasInit(SDL_INIT_GAMEPAD) ? 1 : SDL_InitSubSystem(SDL_INIT_GAMEPAD) ? 1 : -1;
        if (sdl_ready>0) load_user_gamepad_mappings();
    }
    if (sdl_ready<0) return;
    char line[256];
    for (int i=0;i<MAX_PADS;++i) {
        if (!slots[i].gamepad || SDL_GamepadConnected(slots[i].gamepad)) continue;
        snprintf(line,sizeof(line),"Runtime: gamepad %d disconnected",i+1);
        pad_log(line);
        release_gamepad(i);
    }
    static uint64_t last_scan, last_unmapped_scan;
    const uint64_t now=now_us();
    if (!last_unmapped_scan || now-last_unmapped_scan>=250000) {
        last_unmapped_scan=now;
        log_unmapped_joysticks();
    }
    if ((free_slot()<0 && !requests.count) || (last_scan && now-last_scan<250000)) return;
    last_scan=now;
    int count=0;
    SDL_JoystickID *ids=SDL_GetGamepads(&count);
    CfbPadDevice devices[CFB_PAD_OWNER_CANDIDATES];
    uint64_t model_keys[CFB_PAD_OWNER_CANDIDATES];
    int wanted[CFB_PAD_OWNER_CANDIDATES];
    size_t found=0;
    for (int j=0;ids && j<count && found<CFB_PAD_OWNER_CANDIDATES;++j) {
        model_keys[found]=model_key(ids[j]);
        devices[found++]=(CfbPadDevice){ids[j],device_identity(ids[j]),-1};
    }
    SDL_free(ids);
    cfb_pad_assign_resolve(&requests,model_keys,found,wanted);
    CfbPadArrangement plan;
    cfb_pad_owners_arrange(&owners,devices,wanted,found,&plan);
    for (size_t i=0;i<plan.released_count;++i) {
        SDL_CloseGamepad(slots[plan.released[i]].gamepad);
        slots[plan.released[i]].gamepad=NULL;
    }
    for (size_t i=0;i<plan.assigned_count;++i) open_assigned(&plan.assigned[i]);
    for (size_t i=0;i<found;++i)
        if (wanted[i]==CFB_PAD_REQUEST_DISABLED) note_left_out((SDL_JoystickID)devices[i].instance,"disabled by Controller Assignment");
    for (size_t i=0;i<plan.unplaced_count;++i) note_left_out((SDL_JoystickID)plan.unplaced[i],"has no free player");
}
/* Button sources: a host button or key and the PS4 button it presses. The defaults below can be
 * changed per PS4 button with CFB_PAD_MAP (gamepad) and CFB_KEY_MAP (keyboard), e.g.
 * CFB_KEY_MAP="cross=Q,square=Left Shift" or CFB_PAD_MAP="cross=b,circle=a": comma-separated
 * <ps4 button>=<SDL key or gamepad button name>. A mapped PS4 button loses its default sources. The launcher's
 * controller bindings (cfb_pad_bindings.h) are applied the same way first, so CFB_PAD_MAP keeps priority.
 * Sticks and the touchpad keys are set by the launcher only. */
static const struct { const char *name; uint32_t ps; } ps_names[]={
    {"cross",BTN_CROSS}, {"circle",BTN_CIRCLE}, {"square",BTN_SQUARE}, {"triangle",BTN_TRIANGLE},
    {"l1",BTN_L1}, {"r1",BTN_R1}, {"l2",BTN_L2}, {"r2",BTN_R2}, {"l3",BTN_L3}, {"r3",BTN_R3},
    {"options",BTN_OPTIONS}, {"touchpad",BTN_TOUCHPAD},
    {"up",BTN_UP}, {"down",BTN_DOWN}, {"left",BTN_LEFT}, {"right",BTN_RIGHT},
};
typedef struct { int source; uint32_t ps; int custom; } ButtonSource; /* custom: set by a binding or CFB_PAD_MAP, not a built-in default */
typedef struct { ButtonSource entries[48]; size_t count; } ButtonMap;
static ButtonMap pad_map={{
    {SDL_GAMEPAD_BUTTON_SOUTH,BTN_CROSS,0}, {SDL_GAMEPAD_BUTTON_EAST,BTN_CIRCLE,0},
    {SDL_GAMEPAD_BUTTON_WEST,BTN_SQUARE,0}, {SDL_GAMEPAD_BUTTON_NORTH,BTN_TRIANGLE,0},
    {SDL_GAMEPAD_BUTTON_LEFT_SHOULDER,BTN_L1,0}, {SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER,BTN_R1,0},
    {SDL_GAMEPAD_BUTTON_LEFT_STICK,BTN_L3,0}, {SDL_GAMEPAD_BUTTON_RIGHT_STICK,BTN_R3,0},
    {SDL_GAMEPAD_BUTTON_START,BTN_OPTIONS,0}, {SDL_GAMEPAD_BUTTON_BACK,BTN_TOUCHPAD,0},
    {SDL_GAMEPAD_BUTTON_TOUCHPAD,BTN_TOUCHPAD,0},
    {SDL_GAMEPAD_BUTTON_DPAD_UP,BTN_UP,0}, {SDL_GAMEPAD_BUTTON_DPAD_DOWN,BTN_DOWN,0},
    {SDL_GAMEPAD_BUTTON_DPAD_LEFT,BTN_LEFT,0}, {SDL_GAMEPAD_BUTTON_DPAD_RIGHT,BTN_RIGHT,0},
},15};
/* Only the built-in face positions trade places: a launcher binding or CFB_PAD_MAP choice for a face button stays as given. */
static uint32_t pad_button(const ButtonSource *e) {
    const bool face=!e->custom && ((e->source==SDL_GAMEPAD_BUTTON_SOUTH && e->ps==BTN_CROSS) || (e->source==SDL_GAMEPAD_BUTTON_EAST && e->ps==BTN_CIRCLE) ||
                    (e->source==SDL_GAMEPAD_BUTTON_WEST && e->ps==BTN_SQUARE) || (e->source==SDL_GAMEPAD_BUTTON_NORTH && e->ps==BTN_TRIANGLE));
    return face ? cfb_pad_face_button(nintendo_controls,e->ps) : e->ps;
}
static ButtonMap key_map;
static CfbKeyMap keys;
void runtime_pad_set_settings(const char *settings_file) { snprintf(keys_file,sizeof(keys_file),"%s",settings_file ? settings_file : ""); }

static const struct { CfbKeyAction action; uint32_t ps; } key_buttons[]={
    {CFB_KEY_CROSS,BTN_CROSS}, {CFB_KEY_CIRCLE,BTN_CIRCLE}, {CFB_KEY_SQUARE,BTN_SQUARE}, {CFB_KEY_TRIANGLE,BTN_TRIANGLE},
    {CFB_KEY_L1,BTN_L1}, {CFB_KEY_R1,BTN_R1}, {CFB_KEY_L2,BTN_L2}, {CFB_KEY_R2,BTN_R2},
    {CFB_KEY_L3,BTN_L3}, {CFB_KEY_R3,BTN_R3}, {CFB_KEY_OPTIONS,BTN_OPTIONS},
    {CFB_KEY_DPAD_UP,BTN_UP}, {CFB_KEY_DPAD_DOWN,BTN_DOWN}, {CFB_KEY_DPAD_LEFT,BTN_LEFT}, {CFB_KEY_DPAD_RIGHT,BTN_RIGHT},
};
static void load_key_map(void) {
    cfb_keys_load(keys_file,&keys);
    key_map.count=0;
    for (size_t i=0;i<sizeof(key_buttons)/sizeof(*key_buttons);++i)
        key_map.entries[key_map.count++]=(ButtonSource){keys.scancode[key_buttons[i].action],key_buttons[i].ps,0};
}

static char *trim(char *text) {
    while (*text==' ' || *text=='\t') ++text;
    char *end=text+strlen(text);
    while (end>text && (end[-1]==' ' || end[-1]=='\t' || end[-1]=='\r' || end[-1]=='\n')) *--end=0;
    return text;
}

/* Applies a CFB_PAD_MAP/CFB_KEY_MAP value; returns how many entries were used. Bad entries are
 * logged and skipped, so their PS4 button keeps its default. */
static int apply_button_map(ButtonMap *map, const char *spec, bool keyboard) {
    if (!spec || !*spec) return 0;
    char copy[1024];
    snprintf(copy,sizeof(copy),"%s",spec);
    int used=0;
    char *entry=copy;
    while (entry) {
        char *next=strchr(entry,',');
        if (next) *next++=0;
        char *eq=strchr(entry,'=');
        if (!eq) {
            if (*trim(entry)) printf("Runtime: pad map: ignored '%s' (expected button=name)\n",trim(entry));
            entry=next;
            continue;
        }
        *eq=0;
        const char *button=trim(entry), *name=trim(eq+1);
        entry=next;
        uint32_t ps=0;
        for (size_t i=0;i<sizeof(ps_names)/sizeof(*ps_names);++i) if (!SDL_strcasecmp(button,ps_names[i].name)) ps=ps_names[i].ps;
        const int source=!*name ? -1 : keyboard ? (int)SDL_GetScancodeFromName(name) : (int)SDL_GetGamepadButtonFromString(name);
        if (!ps || source<=(keyboard ? (int)SDL_SCANCODE_UNKNOWN : (int)SDL_GAMEPAD_BUTTON_INVALID)) {
            printf("Runtime: pad map: ignored '%s=%s'\n",button,name);
            continue;
        }
        size_t kept=0;
        for (size_t i=0;i<map->count;++i) if (map->entries[i].ps!=ps) map->entries[kept++]=map->entries[i];
        map->count=kept;
        if (map->count<sizeof(map->entries)/sizeof(*map->entries)) map->entries[map->count++]=(ButtonSource){source,ps,1};
        ++used;
    }
    return used;
}

static void load_button_maps(void) {
    static bool loaded;
    if (loaded) return;
    loaded=true;
    load_key_map();
    CfbPadBindings saved;
    cfb_pad_bindings_load(keys_file,&saved);
    char spec[512];
    cfb_pad_bindings_spec(&saved,spec,sizeof(spec));
    char line[600];
    const int bound=apply_button_map(&pad_map,spec,false);
    if (bound) {
        snprintf(line,sizeof(line),"Runtime: pad map: %d controller buttons rebound in the settings (%s)",bound,spec);
        pad_log(line);
    }
    const int pad=apply_button_map(&pad_map,getenv("CFB_PAD_MAP"),false);
    const int keys=apply_button_map(&key_map,getenv("CFB_KEY_MAP"),true);
    if (pad || keys) {
        snprintf(line,sizeof(line),"Runtime: pad map: %d gamepad and %d keyboard buttons remapped",pad,keys);
        pad_log(line);
    }
}

static void key_axis(uint8_t *axis, bool negative, bool positive) {
    if (negative || positive) *axis=(uint8_t)(128-(negative ? 128 : 0)+(positive ? 127 : 0));
}
static atomic_uint direction_sources;
uint32_t runtime_pad_take_direction_sources(void) {
    return atomic_exchange_explicit(&direction_sources,0,memory_order_relaxed);
}
static void note_directions(uint32_t buttons, int source) {
    atomic_fetch_or_explicit(&direction_sources,(buttons&(BTN_UP|BTN_RIGHT|BTN_DOWN|BTN_LEFT))<<source,
                             memory_order_relaxed);
}
/* Past a quarter of its travel: enough to tell a deflected stick from a resting one. */
static uint32_t stick_directions(uint8_t x, uint8_t y) {
    return (x<96 ? BTN_LEFT : 0u) | (x>160 ? BTN_RIGHT : 0u) | (y<96 ? BTN_UP : 0u) | (y>160 ? BTN_DOWN : 0u);
}

/* Player 1 is always connected, so the game never stops at a reconnect prompt; the keyboard's player is too. */
static bool slot_connected(int slot) { return slot==0 || slot==keyboard_slot || slots[slot].gamepad; }
static void sample_host(int slot, PadData *d) {
    memset(d,0,sizeof(*d));
    d->left_x=d->left_y=d->right_x=d->right_y=128;
    d->orientation[3]=1.0f;
    d->timestamp=now_us();
    refresh_gamepads();
    SDL_Gamepad *g=slots[slot].gamepad;
    d->connected=slot_connected(slot);
    d->connected_count=slots[slot].connected_count ? slots[slot].connected_count : d->connected;
    if (cfbgpu_ui_captures_input()) return; /* game dialog open: neutral input */
    const bool *k=slot==keyboard_slot && SDL_WasInit(SDL_INIT_VIDEO) ? SDL_GetKeyboardState(NULL) : NULL;
    load_button_maps();
    if (g) {
        for (size_t i=0;i<pad_map.count;++i)
            if (SDL_GetGamepadButton(g,(SDL_GamepadButton)pad_map.entries[i].source)) d->buttons|=pad_button(&pad_map.entries[i]);
        const uint32_t mapped=d->buttons;
        d->left_x=cfb_stick_axis(SDL_GetGamepadAxis(g,SDL_GAMEPAD_AXIS_LEFTX)); d->left_y=cfb_stick_axis(SDL_GetGamepadAxis(g,SDL_GAMEPAD_AXIS_LEFTY));
        d->right_x=cfb_stick_axis(SDL_GetGamepadAxis(g,SDL_GAMEPAD_AXIS_RIGHTX)); d->right_y=cfb_stick_axis(SDL_GetGamepadAxis(g,SDL_GAMEPAD_AXIS_RIGHTY));
        if (slot==0) {
            note_directions(mapped,CFB_PAD_SOURCE_DPAD);
            note_directions(stick_directions(d->left_x,d->left_y),CFB_PAD_SOURCE_STICK);
        }
        d->l2=cfb_trigger_axis(SDL_GetGamepadAxis(g,SDL_GAMEPAD_AXIS_LEFT_TRIGGER)); d->r2=cfb_trigger_axis(SDL_GetGamepadAxis(g,SDL_GAMEPAD_AXIS_RIGHT_TRIGGER));
        if (d->l2>CFB_TRIGGER_PRESS) d->buttons|=BTN_L2;
        if (d->r2>CFB_TRIGGER_PRESS) d->buttons|=BTN_R2;
        if (mapped & BTN_L2) d->l2=255;
        if (mapped & BTN_R2) d->r2=255;
        if (SDL_GetNumGamepadTouchpads(g)>0) {
            const int fingers=SDL_GetNumGamepadTouchpadFingers(g,0);
            for (int finger=0;finger<fingers && d->touch_count<2;++finger) {
                bool down=false;
                float x=0, y=0;
                if (SDL_GetGamepadTouchpadFinger(g,0,finger,&down,&x,&y,NULL) && down) {
                    d->touches[d->touch_count++]=(PadTouch){.x=touch_axis(x,1919),
                        .y=touch_axis(y,942),.id=(uint8_t)finger};
                }
            }
        }
        // Back/Select on pads without a touch surface is a left-side click.
        if ((d->buttons & BTN_TOUCHPAD) && !d->touch_count) touch_click(d,0);
    }
    /* The keyboard works with or without a gamepad: its buttons add to the pad's, and a stick
     * follows the keys only while one of them is held. */
    if (!k) return;
    uint32_t keyboard=0;
    for (size_t i=0;i<key_map.count;++i) if (k[key_map.entries[i].source]) keyboard|=key_map.entries[i].ps;
    d->buttons|=keyboard;
    if (slot==0) note_directions(keyboard,CFB_PAD_SOURCE_KEYBOARD);
    if (k[keys.scancode[CFB_KEY_TOUCHPAD_LEFT]]) touch_click(d,0);
    if ((d->buttons & BTN_TOUCHPAD) && !d->touch_count) touch_click(d,0); /* a remapped touchpad key */
    if (k[keys.scancode[CFB_KEY_TOUCHPAD_RIGHT]]) touch_click(d,1);
    if (d->buttons & BTN_L2) d->l2=255;
    if (d->buttons & BTN_R2) d->r2=255;
    key_axis(&d->left_x,k[keys.scancode[CFB_KEY_LEFT_STICK_LEFT]],k[keys.scancode[CFB_KEY_LEFT_STICK_RIGHT]]);
    key_axis(&d->left_y,k[keys.scancode[CFB_KEY_LEFT_STICK_UP]],k[keys.scancode[CFB_KEY_LEFT_STICK_DOWN]]);
    key_axis(&d->right_x,k[keys.scancode[CFB_KEY_RIGHT_STICK_LEFT]],k[keys.scancode[CFB_KEY_RIGHT_STICK_RIGHT]]);
    key_axis(&d->right_y,k[keys.scancode[CFB_KEY_RIGHT_STICK_UP]],k[keys.scancode[CFB_KEY_RIGHT_STICK_DOWN]]);
    if (slot==0)
        note_directions((k[keys.scancode[CFB_KEY_LEFT_STICK_LEFT]] ? BTN_LEFT : 0u) |
                        (k[keys.scancode[CFB_KEY_LEFT_STICK_RIGHT]] ? BTN_RIGHT : 0u) |
                        (k[keys.scancode[CFB_KEY_LEFT_STICK_UP]] ? BTN_UP : 0u) |
                        (k[keys.scancode[CFB_KEY_LEFT_STICK_DOWN]] ? BTN_DOWN : 0u),CFB_PAD_SOURCE_KEYBOARD);
}

/* CFB_PAD_FILE=<file>: scripted input for automated runs. The file holds whitespace-separated
 * tokens, re-read when it changes: button names (cross circle square triangle l1 r1 l2 r2 l3 r3
 * options touchpad touchpad_left touchpad_right up down left right) are held while listed;
 * touchpad defaults to a left-side click; lx= ly= rx= ry= (0..255) override
 * the sticks. An empty file releases everything. */
static struct { uint32_t buttons; int stick[4]; int touch_side; } injected={0,{-1,-1,-1,-1},-1};
static int replay_armed;      /* 1 while a CFB_PAD_REPLAY recording plays, 2 once it ended */
static uint64_t replay_start; /* 0: (re)start at the next sample */
static void read_inject(void) {
    static const char *path; static int checked; static uint64_t last_check; static struct timespec mtime;
    if (!checked) { path=getenv("CFB_PAD_FILE"); checked=1; }
    if (!path || !*path) return;
    uint64_t now=now_us();
    if (now-last_check<20000) return;
    last_check=now;
    struct stat st;
    if (stat(path,&st)!=0) return;
#ifdef _WIN32
    /* Whole-second mtimes: the size tells two edits within a second apart. */
    if (st.st_mtime==mtime.tv_sec && st.st_size==mtime.tv_nsec) return;
    mtime=(struct timespec){st.st_mtime,(long)st.st_size};
#else
    if (st.st_mtim.tv_sec==mtime.tv_sec && st.st_mtim.tv_nsec==mtime.tv_nsec) return;
    mtime=st.st_mtim;
#endif
    FILE *f=fopen(path,"r");
    if (!f) return;
    static const char *sticks[]={"lx=","ly=","rx=","ry="};
    injected.buttons=0;
    injected.touch_side=-1;
    for (int i=0;i<4;++i) injected.stick[i]=-1;
    char token[64];
    while (fscanf(f,"%63s",token)==1) {
        if (!strcmp(token,"replay") && replay_armed!=1) { replay_armed=1; replay_start=0; } /* CFB_PAD_REPLAY */
        if (!strcmp(token,"touchpad_left") || !strcmp(token,"touchpad_right")) {
            injected.buttons|=BTN_TOUCHPAD;
            injected.touch_side=!strcmp(token,"touchpad_right");
        }
        for (size_t i=0;i<sizeof(ps_names)/sizeof(*ps_names);++i) if (!strcmp(token,ps_names[i].name)) injected.buttons|=ps_names[i].ps;
        for (int i=0;i<4;++i) if (!strncmp(token,sticks[i],3)) { int v=atoi(token+3); injected.stick[i]=v<0 ? 0 : v>255 ? 255 : v; }
    }
    fclose(f);
    printf("Runtime: pad file: buttons 0x%x sticks %d %d %d %d\n",injected.buttons,
           injected.stick[0],injected.stick[1],injected.stick[2],injected.stick[3]);
}
/* CFB_PAD_RECORD=<file>: F9 starts and stops recording the pad state (gamepad or keyboard) with
 * the time since F9; CFB_PAD_REPLAY=<file> plays such a recording back, started by the token
 * "replay" in CFB_PAD_FILE (scripted tests repeat a route the player ran once). Lines: ms buttons
 * lx ly rx ry l2 r2, written when the state changes. */
typedef struct { uint32_t ms, buttons; uint8_t axes[4], l2, r2; } PadSample;
static FILE *record_file;
static uint64_t record_start;
static PadSample record_last;
static void record_sample(const PadData *d) {
    static const char *path; static int checked, f9_was_down;
    if (!checked) { path=getenv("CFB_PAD_RECORD"); checked=1; }
    if (!path || !*path || !sdl_ready) return;
    const bool *k=SDL_GetKeyboardState(NULL);
    const int f9=k && k[SDL_SCANCODE_F9];
    if (f9 && !f9_was_down) {
        if (record_file) {
            fclose(record_file); record_file=NULL;
            printf("Runtime: pad recording stopped (%s)\n",path);
        } else if ((record_file=fopen(path,"w"))) {
            record_start=now_us();
            memset(&record_last,0xff,sizeof(record_last));
            printf("Runtime: pad recording started (%s, F9 stops)\n",path);
        }
    }
    f9_was_down=f9;
    if (!record_file) return;
    PadSample s={(uint32_t)((now_us()-record_start)/1000),d->buttons,
                 {d->left_x,d->left_y,d->right_x,d->right_y},d->l2,d->r2};
    if (s.buttons==record_last.buttons && !memcmp(s.axes,record_last.axes,4) &&
        s.l2==record_last.l2 && s.r2==record_last.r2) return;
    record_last=s;
    fprintf(record_file,"%u %u %u %u %u %u %u %u\n",s.ms,s.buttons,s.axes[0],s.axes[1],s.axes[2],
            s.axes[3],s.l2,s.r2);
    fflush(record_file);
}
static PadSample *replay; static size_t replay_count, replay_next;
static void replay_sample(PadData *d) {
    if (!replay_armed) return;
    if (!replay_start) {
        static int loaded;
        if (!loaded) {
            loaded=1;
            const char *path=getenv("CFB_PAD_REPLAY");
            FILE *f=path ? fopen(path,"r") : NULL;
            PadSample s; unsigned v[8]; size_t cap=0;
            while (f && fscanf(f,"%u %u %u %u %u %u %u %u",&v[0],&v[1],&v[2],&v[3],&v[4],&v[5],&v[6],&v[7])==8) {
                s=(PadSample){v[0],v[1],{(uint8_t)v[2],(uint8_t)v[3],(uint8_t)v[4],(uint8_t)v[5]},(uint8_t)v[6],(uint8_t)v[7]};
                if (replay_count==cap && !(replay=realloc(replay,(cap=cap ? cap*2 : 1024)*sizeof(*replay)))) break;
                replay[replay_count++]=s;
            }
            if (f) fclose(f);
            printf("Runtime: pad replay of %zu samples from %s\n",replay_count,path ? path : "(unset)");
        }
        replay_start=now_us();
        replay_next=0;
    }
    const uint32_t ms=(uint32_t)((now_us()-replay_start)/1000);
    while (replay_next<replay_count && replay[replay_next].ms<=ms) ++replay_next;
    if (!replay_next) return;
    if (replay_next==replay_count && ms>replay[replay_count-1].ms+500) {
        if (replay_armed==1) { puts("Runtime: pad replay finished"); replay_armed=2; }
        return;
    }
    const PadSample *s=&replay[replay_next-1];
    d->buttons=s->buttons;
    d->left_x=s->axes[0]; d->left_y=s->axes[1]; d->right_x=s->axes[2]; d->right_y=s->axes[3];
    d->l2=s->l2; d->r2=s->r2;
}
/* Buttons of player 1's gamepad and keyboard as mapped, even while the overlay holds the game neutral. */
static uint32_t host_buttons(void) {
    uint32_t buttons=0;
    load_button_maps();
    refresh_gamepads();
    SDL_Gamepad *g=slots[0].gamepad;
    if (g) for (size_t i=0;i<pad_map.count;++i)
        if (SDL_GetGamepadButton(g,(SDL_GamepadButton)pad_map.entries[i].source)) buttons|=pad_button(&pad_map.entries[i]);
    const bool *k=SDL_WasInit(SDL_INIT_VIDEO) ? SDL_GetKeyboardState(NULL) : NULL;
    if (k) for (size_t i=0;i<key_map.count;++i) if (k[key_map.entries[i].source]) buttons|=key_map.entries[i].ps;
    return buttons;
}
/* Buttons for the port's save list (sceSaveDataDialog), polled by the overlay every frame while
 * it is open: the game stops reading the pad during the dialog. Gamepad and keyboard as mapped,
 * scripted input, and the left stick as up/down. */
static uint32_t list_buttons(void) {
    pthread_mutex_lock(&lock);
    read_inject();
    uint32_t buttons=host_buttons()|injected.buttons;
    SDL_Gamepad *g=slots[0].gamepad;
    if (g) {
        const int y=SDL_GetGamepadAxis(g,SDL_GAMEPAD_AXIS_LEFTY);
        if (y<-16000) buttons|=BTN_UP;
        else if (y>16000) buttons|=BTN_DOWN;
    }
    if (injected.stick[1]>=0 && injected.stick[1]<64) buttons|=BTN_UP;
    else if (injected.stick[1]>192) buttons|=BTN_DOWN;
    pthread_mutex_unlock(&lock);
    return buttons;
}
static void sample_player1_scripts(PadData *d) {
    record_sample(d);
    read_inject();
    replay_sample(d);
    d->buttons|=injected.buttons;
    if (injected.touch_side>=0) touch_click(d,injected.touch_side);
    else if ((d->buttons & BTN_TOUCHPAD) && !d->touch_count) touch_click(d,0);
    if (injected.buttons & BTN_L2) d->l2=255;
    if (injected.buttons & BTN_R2) d->r2=255;
    uint8_t *axes[4]={&d->left_x,&d->left_y,&d->right_x,&d->right_y};
    for (int i=0;i<4;++i) if (injected.stick[i]>=0) *axes[i]=(uint8_t)injected.stick[i];
    uint32_t scripted=injected.buttons;
    if (replay_armed==1) scripted|=d->buttons | stick_directions(d->left_x,d->left_y);
    if (injected.stick[0]>=0 || injected.stick[1]>=0) scripted|=stick_directions(d->left_x,d->left_y);
    note_directions(scripted,CFB_PAD_SOURCE_SCRIPT);
}

/* Weak: the pad is also linked into tests without the online overlay. */
__attribute__((weak)) uint32_t runtime_online_menu_buttons(uint32_t buttons);
__attribute__((weak)) int runtime_online_menu_captures(void);
static int overlay_captures(void) {
    return cfbgpu_ui_captures_input() || (runtime_online_menu_captures && runtime_online_menu_captures());
}

static void sample(int slot, PadData *d) {
    PadSlot *s=&slots[slot];
    sample_host(slot,d);
    if (slot==0 && runtime_online_menu_buttons) d->buttons=runtime_online_menu_buttons(d->buttons);
    /* After a dialog closes, buttons still held (the Cross that accepted a name) stay hidden until
     * released: the game would take them as a new press. */
    if (overlay_captures()) { s->hold_after_capture=1; return; }
    if (slot==0) sample_player1_scripts(d);
    if (s->hold_after_capture) {
        if (d->buttons) d->buttons=0;
        else s->hold_after_capture=0;
    }
}

static ABI int32_t pad_init(void) {
    pthread_mutex_lock(&lock); initialized=1; pthread_mutex_unlock(&lock);
    cfbgpu_choice_set_input(list_buttons);
    return 0;
}
/* The slot of an open pad handle, or -1. */
static int open_slot(int32_t handle) { return handle>=1 && handle<=MAX_PADS && slots[handle-1].opened ? handle-1 : -1; }
static ABI int32_t pad_open(int32_t user, int32_t type, int32_t index, const void *param) {
    (void)param;
    if (!initialized) return ERR_NOT_INITIALIZED;
    if (type!=0 && type!=2) return ERR_INVALID_ARG; /* standard / special port */
    if (index) return ERR_INVALID_ARG;
    const int player=runtime_user_player(user);
    if (!player) return ERR_USER_NOT_LOGIN;
    pthread_mutex_lock(&lock);
    PadSlot *s=&slots[player-1];
    const bool already=s->opened;
    if (!already) { s->opened=true; s->user=user; }
    init_owners();
    const bool keyboard=player-1==keyboard_slot;
    pthread_mutex_unlock(&lock);
    if (already) return ERR_ALREADY_OPENED;
    printf("Runtime: pad %d opened for user %d (%s)\n",player,user,keyboard ? "SDL gamepad or keyboard" : "SDL gamepad");
    return player;
}
static ABI int32_t pad_close(int32_t handle) {
    const int slot=open_slot(handle);
    if (slot<0) return ERR_INVALID_HANDLE;
    slots[slot].opened=false; return 0;
}
static ABI int32_t pad_read_state(int32_t handle, PadData *data) {
    const int slot=open_slot(handle);
    if (slot<0) return ERR_INVALID_HANDLE;
    if (!data) return ERR_INVALID_ARG;
    pthread_mutex_lock(&lock);
    sample(slot,data); ++reads;
    pthread_mutex_unlock(&lock);
    return 0;
}
/* Buffered read: the port samples once per call, so one entry is returned. */
static ABI int32_t pad_read(int32_t handle, PadData *data, int32_t count) {
    if (open_slot(handle)<0) return ERR_INVALID_HANDLE;
    if (!data || count<1 || count>64) return ERR_INVALID_ARG;
    pad_read_state(handle,data);
    return 1;
}
static ABI int32_t pad_info(int32_t handle, ControllerInfo *info) {
    const int slot=open_slot(handle);
    if (slot<0) return ERR_INVALID_HANDLE;
    if (!info) return ERR_INVALID_ARG;
    memset(info,0,sizeof(*info));
    info->pixel_density=44.86f; info->resolution_x=1920; info->resolution_y=943;
    info->dead_zone_left=info->dead_zone_right=2;
    info->connection_type=0; info->device_class=0;
    pthread_mutex_lock(&lock);
    refresh_gamepads();
    info->connected=slot_connected(slot);
    info->connected_count=slots[slot].connected_count ? slots[slot].connected_count : info->connected;
    pthread_mutex_unlock(&lock);
    return 0;
}
static ABI int32_t pad_vibration(int32_t handle, const uint8_t *param) {
    const int slot=open_slot(handle);
    if (slot<0) return ERR_INVALID_HANDLE;
    if (!param) return ERR_INVALID_ARG;
    pthread_mutex_lock(&lock);
    refresh_gamepads();
    SDL_Gamepad *g=slots[slot].gamepad;
    if (g) SDL_RumbleGamepad(g,(uint16_t)(param[0]*257),(uint16_t)(param[1]*257),1000);
    pthread_mutex_unlock(&lock);
    return 0;
}
static ABI int32_t pad_ok_handle(int32_t handle) { return open_slot(handle)>=0 ? 0 : ERR_INVALID_HANDLE; }
static ABI int32_t pad_ok_handle_flag(int32_t handle, uint8_t flag) { (void)flag; return pad_ok_handle(handle); }

static ABI int32_t pad_light_bar(int32_t handle, const uint8_t *rgb) {
    (void)rgb; return pad_ok_handle(handle);
}
/* scePadGetHandle: the handle scePadOpen returned for this user's standard port. */
static ABI int32_t pad_get_handle(int32_t user, int32_t type, int32_t index) {
    if (!initialized) return ERR_NOT_INITIALIZED;
    if ((type!=0 && type!=2) || index) return ERR_INVALID_ARG;
    int32_t handle=ERR_NO_HANDLE;
    pthread_mutex_lock(&lock);
    for (int i=0;i<MAX_PADS;++i) if (slots[i].opened && slots[i].user==user) handle=i+1;
    pthread_mutex_unlock(&lock);
    return handle;
}
static const RuntimeExport exports[]={
    {"scePadGetHandle",pad_get_handle},
    {"scePadSetLightBar",pad_light_bar}, {"scePadResetLightBar",pad_ok_handle},
    {"scePadInit",pad_init}, {"scePadOpen",pad_open}, {"scePadClose",pad_close},
    {"scePadReadState",pad_read_state}, {"scePadRead",pad_read},
    {"scePadGetControllerInformation",pad_info}, {"scePadSetVibration",pad_vibration},
    {"scePadResetOrientation",pad_ok_handle},
    {"scePadSetAngularVelocityDeadbandState",pad_ok_handle_flag}, {"scePadSetTiltCorrectionState",pad_ok_handle_flag},
    {"scePadSetMotionSensorState",pad_ok_handle_flag},
};
uintptr_t runtime_pad_resolve(const char *name) { return RUNTIME_LOOKUP(exports,name); }
void runtime_pad_report(void) {
    printf("Runtime: pad reads=%zu",reads);
    for (int i=0;i<MAX_PADS;++i) printf(", gamepad %d=%s",i+1,slots[i].gamepad ? SDL_GetGamepadName(slots[i].gamepad) : "none");
    putchar('\n');
}
