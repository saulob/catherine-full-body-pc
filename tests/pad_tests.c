/* Gamepad input without a window: SDL3 virtual joysticks (every physical joystick backend off) read through the
 * port's libScePad. The user gamecontrollerdb.txt is loaded once per process, so each mapping scenario runs in a fresh
 * child process of this executable with its own temporary folder. */
#include "runtime.h"
#include "cfb_pad_axes.h"
#include "cfb_pad_mapping.h"
#include "interface_probe.h"
#include <SDL3/SDL.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <windows.h>
#endif

static int checks, failures;
#define CHECK(condition) do { ++checks; if (!(condition)) { ++failures; printf("FAIL line %d: %s\n", __LINE__, #condition); } } while (0)

#define BTN_L2 0x100u
#define BTN_R2 0x200u
#define BTN_CROSS 0x4000u
#define BTN_CIRCLE 0x2000u
#define BTN_SQUARE 0x8000u
#define BTN_TRIANGLE 0x1000u
#define BTN_OPTIONS 0x8u

const char *runtime_symbol(const char *nid) { return nid; }
uintptr_t runtime_lookup(const RuntimeExport *table, size_t count, const char *nid) {
    for (size_t i=0;i<count;++i) if (!strcmp(nid,table[i].name)) return (uintptr_t)table[i].function;
    return 0;
}
void runtime_user_login(int player) { (void)player; }
int runtime_user_player(int32_t user) { return user>=1 && user<=4 ? user : 0; }
int cfbgpu_ui_captures_input(void) { return 0; }
void cfbgpu_choice_set_input(uint32_t (*buttons)(void)) { (void)buttons; }

typedef int32_t (ABI *Init)(void);
typedef int32_t (ABI *Open)(int32_t, int32_t, int32_t, const void *);
typedef int32_t (ABI *Read)(int32_t, uint8_t *);
typedef int32_t (ABI *Vibrate)(int32_t, const uint8_t *);

static void *pad(const char *name) { void *f=(void *)runtime_pad_resolve(name); CHECK(f!=NULL); return f; }

#define MAX_LINES 512
static char lines[MAX_LINES][512];
static int line_count;
static void log_sink(const char *line) { if (line_count<MAX_LINES) snprintf(lines[line_count++],sizeof(lines[0]),"%s",line); }
static int lines_with(const char *a, const char *b) {
    int n=0;
    for (int i=0;i<line_count;++i) n+=strstr(lines[i],a) && strstr(lines[i],b);
    return n;
}
static int first_line_with(const char *text) {
    for (int i=0;i<line_count;++i) if (strstr(lines[i],text)) return i;
    return -1;
}
#define UNMAPPED "joystick without a gamepad mapping"

typedef struct { SDL_JoystickID id; SDL_Joystick *joystick; } Virtual;

static Virtual attach_desc(SDL_VirtualJoystickDesc *desc) {
    Virtual v={SDL_AttachVirtualJoystick(desc),NULL};
    CHECK(v.id!=0);
    v.joystick=SDL_OpenJoystick(v.id);
    CHECK(v.joystick!=NULL);
    return v;
}
static int rumbles;
static bool SDLCALL count_rumble(void *userdata, Uint16 low, Uint16 high) {
    (void)userdata; (void)low; (void)high;
    ++rumbles;
    return true;
}
static Virtual attach_gamepad(int n) {
    SDL_VirtualJoystickDesc desc;
    SDL_INIT_INTERFACE(&desc);
    desc.Rumble=count_rumble;
    desc.type=SDL_JOYSTICK_TYPE_GAMEPAD;
    desc.naxes=SDL_GAMEPAD_AXIS_COUNT;
    desc.nbuttons=SDL_GAMEPAD_BUTTON_COUNT;
    desc.vendor_id=0x045e;
    desc.product_id=(Uint16)(0x0b00+n);
    char name[32];
    snprintf(name,sizeof(name),"Virtual pad %d",n);
    desc.name=name;
    return attach_desc(&desc);
}
static Virtual attach_unmapped_named(const char *name, Uint16 vendor, Uint16 product) {
    SDL_VirtualJoystickDesc desc;
    SDL_INIT_INTERFACE(&desc);
    desc.type=SDL_JOYSTICK_TYPE_UNKNOWN;
    desc.naxes=6;
    desc.nbuttons=15;
    desc.vendor_id=vendor;
    desc.product_id=product;
    desc.name=name;
    return attach_desc(&desc);
}
static Virtual attach_unmapped(int n) {
    char name[32];
    snprintf(name,sizeof(name),"Unmapped pad %d",n);
    return attach_unmapped_named(name,0x1234,(Uint16)(0x5000+n));
}
static void detach(Virtual v) {
    SDL_CloseJoystick(v.joystick);
    CHECK(SDL_DetachVirtualJoystick(v.id));
}
static void guid_text(SDL_JoystickID id, char guid[33]) { SDL_GUIDToString(SDL_GetJoystickGUIDForID(id),guid,33); }

static void press(Virtual v, int button, bool down) {
    CHECK(SDL_SetJoystickVirtualButton(v.joystick,button,down));
    SDL_UpdateJoysticks();
}
static void set_axis(Virtual v, int axis, int value) {
    CHECK(SDL_SetJoystickVirtualAxis(v.joystick,axis,(Sint16)value));
    SDL_UpdateJoysticks();
}

typedef struct { uint32_t buttons; uint8_t lx, ly, rx, ry, l2, r2, connected; } State;
static State read_state(int32_t handle) {
    uint8_t raw[120];
    memset(raw,0xcc,sizeof(raw));
    CHECK(((Read)pad("scePadReadState"))(handle,raw)==0);
    State s;
    memcpy(&s.buttons,raw,4);
    s.lx=raw[4]; s.ly=raw[5]; s.rx=raw[6]; s.ry=raw[7]; s.l2=raw[8]; s.r2=raw[9]; s.connected=raw[76];
    return s;
}
static void scan_for(int ms, int32_t handle) {
    for (int waited=0;waited<ms;waited+=50) { SDL_Delay(50); SDL_UpdateJoysticks(); read_state(handle); }
}

static void write_text(const char *path, const char *text) {
    FILE *f=fopen(path,"wb");
    CHECK(f!=NULL);
    if (!f) return;
    fputs(text,f);
    fclose(f);
}
static char *read_text(const char *path) { return (char *)SDL_LoadFile(path,NULL); }

static void db_line(char *out, size_t size, SDL_JoystickID id, const char *name, const char *buttons) {
    char guid[33];
    guid_text(id,guid);
    snprintf(out,size,"%s,%s,%s,leftshoulder:b4,rightshoulder:b5,back:b6,start:b7,leftx:a0,lefty:a1,rightx:a2,righty:a3,"
             "lefttrigger:a4,righttrigger:a5,platform:%s,\n",guid,name,buttons,SDL_GetPlatform());
}
#define BUTTONS_ABXY "a:b0,b:b1,x:b2,y:b3"

/* The runtime reads its variables with getenv: the C runtime's copy, which SDL's setenv does not update on Windows. */
static int set_crt_env(const char *name, const char *value) {
#ifdef _WIN32
    return _putenv_s(name,value);
#else
    return value[0] ? setenv(name,value,1) : unsetenv(name);
#endif
}

static void disable_physical_joysticks(void) {
    static const char *const backends[]={"SDL_JOYSTICK_HIDAPI","SDL_JOYSTICK_RAWINPUT","SDL_JOYSTICK_DIRECTINPUT",
                                         "SDL_XINPUT_ENABLED","SDL_JOYSTICK_WGI","SDL_JOYSTICK_GAMEINPUT","SDL_JOYSTICK_MFI",
                                         "SDL_JOYSTICK_LINUX_CLASSIC","SDL_JOYSTICK_LINUX_DEADZONES"};
    for (size_t i=0;i<sizeof(backends)/sizeof(*backends);++i) SDL_SetHint(backends[i],"0");
    SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS,"1");
}

static char db_path[600];
static void scenario_start(const char *dir) {
    disable_physical_joysticks();
    char settings[600];
    snprintf(settings,sizeof(settings),"%s/cfb.ini",dir);
    snprintf(db_path,sizeof(db_path),"%s/gamecontrollerdb.txt",dir);
    runtime_pad_set_settings(settings);
    runtime_pad_set_log_sink(log_sink);
}
static void init_sdl(void) {
    if (!SDL_InitSubSystem(SDL_INIT_GAMEPAD)) { printf("SDL gamepad subsystem unavailable (%s)\n",SDL_GetError()); exit(1); }
}
static int32_t open_player(int player) {
    const int32_t handle=((Open)pad("scePadOpen"))(player,0,0,NULL);
    CHECK(handle==player);
    return handle;
}

/* The unmapped line: name, GUID, VID:PID, virtual, mapping state; nothing private. */
static void check_unmapped_line(const char *name, SDL_JoystickID id, const char *vid_pid) {
    char guid[33];
    guid_text(id,guid);
    CHECK(strlen(guid)==32 && strspn(guid,"0123456789abcdef")==32);
    CHECK(lines_with(UNMAPPED,guid)==1);
    char expect[200];
    snprintf(expect,sizeof(expect),"%s (guid %s, %s, virtual, gamepad mapping none)",name,guid,vid_pid);
    CHECK(lines_with(UNMAPPED,expect)==1);
    for (int i=0;i<line_count;++i) {
        if (!strstr(lines[i],UNMAPPED)) continue;
        CHECK(!SDL_strcasestr(lines[i],"serial") && !strstr(lines[i],"\\\\?\\") && !strstr(lines[i],"/dev/") && !strstr(lines[i],"HID#"));
    }
}

/* No file, or one that holds nothing usable: startup goes on, unmapped joysticks are reported once, mapped pads work. */
static int scenario_unmapped(const char *name, const char *dir) {
    scenario_start(dir);
    if (!strcmp(name,"empty")) write_text(db_path,"");
    if (!strcmp(name,"malformed")) write_text(db_path,"this is not a mapping\n0,1,2\n\n# nothing\nzz,Bad GUID,a:b0,\n");
    if (!strcmp(name,"directory")) CHECK(SDL_CreateDirectory(db_path));
#ifdef _WIN32
    HANDLE locked=INVALID_HANDLE_VALUE;
    if (!strcmp(name,"inaccessible")) {
        write_text(db_path,"# held open without sharing\n");
        locked=CreateFileA(db_path,GENERIC_READ,0,NULL,OPEN_EXISTING,FILE_ATTRIBUTE_NORMAL,NULL);
        CHECK(locked!=INVALID_HANDLE_VALUE);
    }
#endif
    init_sdl();
    CHECK(((Init)pad("scePadInit"))()==0);
    const int32_t p1=open_player(1);

    Virtual mapped=attach_gamepad(1);
    Virtual u1=attach_unmapped(1);
    scan_for(700,p1);
    CHECK(SDL_IsGamepad(mapped.id) && !SDL_IsGamepad(u1.id));
    CHECK(lines_with("gamepad 1 connected","Virtual pad 1")==1);
    CHECK(lines_with(UNMAPPED,"Virtual pad")==0);

    const int load_lines=lines_with("gamepad mappings","");
    if (!strcmp(name,"missing")) CHECK(load_lines==0);
    else if (!strcmp(name,"empty") || !strcmp(name,"malformed")) CHECK(load_lines==1 && lines_with("0 gamepad mappings read from",db_path)==1);
    else if (!strcmp(name,"inaccessible")) CHECK(load_lines==1 && lines_with("gamepad mappings not read from",db_path)==1);
    else CHECK(load_lines==1 && lines_with("gamepad mappings not read from",db_path)+lines_with("0 gamepad mappings read from",db_path)==1);
#ifdef _WIN32
    if (locked!=INVALID_HANDLE_VALUE) CloseHandle(locked);
#endif

    check_unmapped_line("Unmapped pad 1",u1.id,"1234:5001");
    CHECK(lines_with(UNMAPPED,"")==1);
    scan_for(800,p1);
    CHECK(lines_with(UNMAPPED,"")==1);

    /* A second device gets its own line; an identical one (same GUID) is the same identity. */
    Virtual u2=attach_unmapped(2), twin=attach_unmapped(2);
    scan_for(600,p1);
    CHECK(lines_with(UNMAPPED,"Unmapped pad 2")==1 && lines_with(UNMAPPED,"")==2);

    /* Reconnection and connect cycles: the same identity is never reported again in this execution. */
    detach(u1);
    scan_for(400,p1);
    for (int cycle=0;cycle<6;++cycle) {
        u1=attach_unmapped(1);
        scan_for(300,p1);
        detach(u1);
        scan_for(300,p1);
    }
    CHECK(lines_with(UNMAPPED,"Unmapped pad 1")==1 && lines_with(UNMAPPED,"")==2);

    /* Missing name and VID:PID: nothing is invented. */
    Virtual bare=attach_unmapped_named(NULL,0,0);
    scan_for(400,p1);
    CHECK(lines_with(UNMAPPED,"")==3);
    const int bare_line=first_line_with("(guid ");
    CHECK(bare_line>=0);
    char bare_guid[33];
    guid_text(bare.id,bare_guid);
    CHECK(lines_with(UNMAPPED,bare_guid)==1 && lines_with(UNMAPPED,"0000:0000")==0);
    CHECK(lines_with(UNMAPPED,"(null)")==0);

    /* The mapped pad keeps working and the unmapped devices never take a slot. */
    press(mapped,SDL_GAMEPAD_BUTTON_SOUTH,true);
    CHECK(read_state(p1).buttons&BTN_CROSS);
    press(mapped,SDL_GAMEPAD_BUTTON_SOUTH,false);
    CHECK(!(read_state(p1).buttons&BTN_CROSS));
    CHECK(lines_with("gamepad 2 connected","")==0);
    CHECK(lines_with("gamepad mappings","")==load_lines);
    detach(bare); detach(u2); detach(twin);
    SDL_CloseJoystick(mapped.joystick);
    return 0;
}

/* The player's file makes unmapped devices gamepads before the first enumeration, keeps SDL's own mappings and lets a
 * file line replace an automatic one. */
static int scenario_valid(const char *dir) {
    scenario_start(dir);
    init_sdl();
    Virtual u[4];
    for (int n=0;n<4;++n) u[n]=attach_unmapped(n+1);
    Virtual extra=attach_unmapped(5);
    Virtual overridden=attach_gamepad(7);
    SDL_Delay(100);
    SDL_UpdateJoysticks();
    for (int n=0;n<4;++n) CHECK(!SDL_IsGamepad(u[n].id));
    CHECK(SDL_IsGamepad(overridden.id));

    int builtin_count=0;
    char **builtin=SDL_GetGamepadMappings(&builtin_count);
    CHECK(builtin && builtin_count>100);

    char text[8192]="# the player's own mappings\n\nnot a mapping line\n0300000000000000000000000000dead,Another platform,a:b0,platform:NotThisPlatform,\n";
    char line[600];
    for (int n=0;n<4;++n) {
        char name[32];
        snprintf(name,sizeof(name),"Mapped %d",n+1);
        db_line(line,sizeof(line),u[n].id,name,BUTTONS_ABXY);
        strncat(text,line,sizeof(text)-strlen(text)-1);
    }
    db_line(line,sizeof(line),overridden.id,"FIRST OVERRIDE",BUTTONS_ABXY);
    strncat(text,line,sizeof(text)-strlen(text)-1);
    db_line(line,sizeof(line),overridden.id,"USER OVERRIDE","a:b1,b:b0,x:b2,y:b3");
    strncat(text,line,sizeof(text)-strlen(text)-1);
    write_text(db_path,text);
#ifdef _WIN32
    CHECK(SetFileAttributesA(db_path,FILE_ATTRIBUTE_READONLY));
#endif

    /* The first read starts the runtime's SDL setup: the file is read there, before it looks for gamepads. */
    CHECK(((Init)pad("scePadInit"))()==0);
    const int32_t p1=open_player(1);
    read_state(p1);
    for (int n=0;n<4;++n) CHECK(SDL_IsGamepad(u[n].id));
    CHECK(!SDL_IsGamepad(extra.id));
    /* Four new GUIDs and the device whose automatic mapping is replaced; a repeated GUID is not counted twice. */
    CHECK(lines_with("gamepad mappings","")==1 && lines_with("5 gamepad mappings read from",db_path)==1);
    const int loaded=first_line_with("gamepad mappings read from"), connected=first_line_with("gamepad 1 connected");
    CHECK(loaded>=0 && connected>loaded);
    CHECK(lines_with(UNMAPPED,"")==1 && lines_with(UNMAPPED,"Unmapped pad 5")==1);
    for (int n=0;n<4;++n) {
        char name[32];
        snprintf(name,sizeof(name),"Unmapped pad %d ",n+1);
        CHECK(lines_with(UNMAPPED,name)==0);
    }

    /* SDL's own mappings are all still there, and the repeated GUID took the later line. */
    int after_count=0;
    char **after=SDL_GetGamepadMappings(&after_count);
    CHECK(after && after_count==builtin_count+5);
    int lost=0;
    for (int i=0;builtin && after && i<builtin_count;++i) {
        bool kept=false;
        for (int j=0;j<after_count && !kept;++j) kept=!strcmp(builtin[i],after[j]);
        lost+=!kept;
    }
    CHECK(lost==0);
    SDL_free(builtin);
    SDL_free(after);
    char *mapping=SDL_GetGamepadMappingForID(overridden.id);
    CHECK(mapping && strstr(mapping,"USER OVERRIDE") && !strstr(mapping,"FIRST OVERRIDE"));
    SDL_free(mapping);

    /* Players 1 to 4 take the newly mapped devices in slot order. */
    scan_for(1200,p1);
    int32_t handles[4]={p1,0,0,0};
    for (int n=1;n<4;++n) handles[n]=open_player(n+1);
    for (int n=0;n<4;++n) {
        char who[40], what[40];
        snprintf(who,sizeof(who),"gamepad %d connected",n+1);
        snprintf(what,sizeof(what),"Mapped %d",n+1);
        CHECK(lines_with(who,what)==1);
    }
    for (int n=0;n<4;++n) {
        press(u[n],0,true);
        for (int m=0;m<4;++m) CHECK(((read_state(handles[m]).buttons&BTN_CROSS)!=0)==(m==n));
        press(u[n],0,false);
    }

    /* Hot-unplug frees the slot; the override device then takes it, with its mapping's a:b1. */
    detach(u[1]);
    scan_for(600,p1);
    CHECK(lines_with("gamepad 2 disconnected","")==1 && lines_with("gamepad 2 connected","USER OVERRIDE")==1);
    press(overridden,1,true);
    CHECK(read_state(handles[1]).buttons&BTN_CROSS);
    press(overridden,1,false);
    press(overridden,0,true);
    CHECK(read_state(handles[1]).buttons&BTN_CIRCLE);
    press(overridden,0,false);

    scan_for(600,p1);
    CHECK(lines_with("gamepad mappings","")==1 && lines_with(UNMAPPED,"")==1);
    char *kept=read_text(db_path);
    CHECK(kept && !strcmp(kept,text));
    SDL_free(kept);
#ifdef _WIN32
    SetFileAttributesA(db_path,FILE_ATTRIBUTE_NORMAL);
#endif
    for (int n=0;n<4;++n) if (n!=1) SDL_CloseJoystick(u[n].joystick);
    SDL_CloseJoystick(extra.joystick);
    SDL_CloseJoystick(overridden.joystick);
    return 0;
}

/* SDL_GAMECONTROLLERCONFIG, read by SDL at init, is not replaced by the file for the same GUID. */
static int scenario_env(const char *dir) {
    scenario_start(dir);
    SDL_InitSubSystem(SDL_INIT_JOYSTICK);
    Virtual first=attach_unmapped(1);
    char env[600], guid1[33];
    guid_text(first.id,guid1);
    detach(first);
    SDL_QuitSubSystem(SDL_INIT_JOYSTICK);
    snprintf(env,sizeof(env),"%s,FROM ENV,a:b0,b:b1,leftx:a0,lefty:a1,platform:%s,",guid1,SDL_GetPlatform());
    CHECK(SDL_setenv_unsafe("SDL_GAMECONTROLLERCONFIG",env,1)==0);
    init_sdl();

    Virtual u1=attach_unmapped(1), u2=attach_unmapped(2);
    SDL_Delay(100);
    SDL_UpdateJoysticks();
    CHECK(SDL_IsGamepad(u1.id) && !SDL_IsGamepad(u2.id));
    char text[1400], line[600];
    db_line(line,sizeof(line),u1.id,"FROM FILE",BUTTONS_ABXY);
    snprintf(text,sizeof(text),"%s",line);
    db_line(line,sizeof(line),u2.id,"FILE ONLY",BUTTONS_ABXY);
    strncat(text,line,sizeof(text)-strlen(text)-1);
    write_text(db_path,text);

    CHECK(((Init)pad("scePadInit"))()==0);
    const int32_t p1=open_player(1);
    read_state(p1);
    char *first_mapping=SDL_GetGamepadMappingForID(u1.id);
    CHECK(first_mapping && strstr(first_mapping,"FROM ENV") && !strstr(first_mapping,"FROM FILE"));
    SDL_free(first_mapping);
    CHECK(SDL_IsGamepad(u2.id));
    CHECK(lines_with("1 gamepad mappings read from",db_path)==1 && lines_with(UNMAPPED,"")==0);
    scan_for(600,p1);
    CHECK(lines_with("gamepad 1 connected","FROM ENV")==1 && lines_with("gamepad 2 connected","FILE ONLY")==1);
    SDL_CloseJoystick(u1.joystick); SDL_CloseJoystick(u2.joystick);
    return 0;
}

/* CFB_PAD_MAP rebinding, the default layout, sticks, triggers and vibration are the same with a user file loaded. */
static int scenario_rebind(const char *dir) {
    scenario_start(dir);
    CHECK(set_crt_env("CFB_PAD_MAP","cross=b,circle=a")==0);
    init_sdl();
    Virtual v=attach_gamepad(1);
    char line[600];
    db_line(line,sizeof(line),v.id,"Remapped by file",BUTTONS_ABXY);
    write_text(db_path,line);
    CHECK(((Init)pad("scePadInit"))()==0);
    const int32_t p1=open_player(1);
    scan_for(300,p1);
    CHECK(lines_with("gamepad mappings read from",db_path)==1 && lines_with("gamepad 1 connected","Remapped by file")==1);

    press(v,SDL_GAMEPAD_BUTTON_EAST,true);
    State s=read_state(p1);
    CHECK((s.buttons&BTN_CROSS) && !(s.buttons&BTN_CIRCLE));
    press(v,SDL_GAMEPAD_BUTTON_EAST,false);
    press(v,SDL_GAMEPAD_BUTTON_SOUTH,true);
    s=read_state(p1);
    CHECK((s.buttons&BTN_CIRCLE) && !(s.buttons&BTN_CROSS));
    press(v,SDL_GAMEPAD_BUTTON_SOUTH,false);
    press(v,SDL_GAMEPAD_BUTTON_WEST,true);
    CHECK(read_state(p1).buttons==BTN_SQUARE);
    press(v,SDL_GAMEPAD_BUTTON_WEST,false);
    CHECK(read_state(p1).buttons==0);
    SDL_CloseJoystick(v.joystick);
    return 0;
}

/* Launcher bindings in cfb.ini: applied as CFB_PAD_MAP entries; invalid lines keep the default; L2 keeps its trigger. */
static int scenario_saved(const char *dir) {
    scenario_start(dir);
    char settings[600];
    snprintf(settings,sizeof(settings),"%s/cfb.ini",dir);
    write_text(settings,"pad_cross = b\npad_l2 = x\npad_circle = guide\npad_square = lefttrigger\npad_triangle = nonsense\n");
    init_sdl();
    Virtual v=attach_gamepad(1);
    CHECK(((Init)pad("scePadInit"))()==0);
    const int32_t p1=open_player(1);
    scan_for(300,p1);
    CHECK(lines_with("rebound in the settings","cross=b,l2=x")==1);

    press(v,SDL_GAMEPAD_BUTTON_EAST,true);
    CHECK(read_state(p1).buttons==(BTN_CROSS|BTN_CIRCLE));
    press(v,SDL_GAMEPAD_BUTTON_EAST,false);
    press(v,SDL_GAMEPAD_BUTTON_SOUTH,true);
    CHECK(read_state(p1).buttons==0);
    press(v,SDL_GAMEPAD_BUTTON_SOUTH,false);
    press(v,SDL_GAMEPAD_BUTTON_WEST,true);
    State s=read_state(p1);
    CHECK(s.buttons==(BTN_SQUARE|BTN_L2) && s.l2==255);
    press(v,SDL_GAMEPAD_BUTTON_WEST,false);
    press(v,SDL_GAMEPAD_BUTTON_NORTH,true);
    CHECK(read_state(p1).buttons==BTN_TRIANGLE);
    press(v,SDL_GAMEPAD_BUTTON_NORTH,false);
    set_axis(v,SDL_GAMEPAD_AXIS_LEFT_TRIGGER,32767);
    s=read_state(p1);
    CHECK((s.buttons&BTN_L2) && s.l2==255);
    set_axis(v,SDL_GAMEPAD_AXIS_LEFT_TRIGGER,-32768);
    CHECK(read_state(p1).buttons==0);
    SDL_CloseJoystick(v.joystick);
    return 0;
}

/* CFB_PAD_MAP keeps priority over the launcher's bindings for the buttons it names; the others stay as saved. */
static int scenario_saved_env(const char *dir) {
    scenario_start(dir);
    char settings[600];
    snprintf(settings,sizeof(settings),"%s/cfb.ini",dir);
    write_text(settings,"pad_cross = b\npad_square = a\n");
    CHECK(set_crt_env("CFB_PAD_MAP","cross=y")==0);
    init_sdl();
    Virtual v=attach_gamepad(1);
    CHECK(((Init)pad("scePadInit"))()==0);
    const int32_t p1=open_player(1);
    scan_for(300,p1);
    CHECK(lines_with("rebound in the settings","")==1 && lines_with("1 gamepad and 0 keyboard buttons remapped","")==1);
    press(v,SDL_GAMEPAD_BUTTON_NORTH,true);
    CHECK(read_state(p1).buttons==(BTN_CROSS|BTN_TRIANGLE));
    press(v,SDL_GAMEPAD_BUTTON_NORTH,false);
    press(v,SDL_GAMEPAD_BUTTON_EAST,true);
    CHECK(read_state(p1).buttons==BTN_CIRCLE);
    press(v,SDL_GAMEPAD_BUTTON_EAST,false);
    press(v,SDL_GAMEPAD_BUTTON_SOUTH,true);
    CHECK(read_state(p1).buttons==BTN_SQUARE);
    press(v,SDL_GAMEPAD_BUTTON_SOUTH,false);
    SDL_CloseJoystick(v.joystick);
    return 0;
}

/* The launcher's former Controller Rumble line no longer reaches the controller: the game's own Vibration option decides
 * by calling scePadSetVibration or not. */
static int scenario_legacy_rumble(const char *dir) {
    scenario_start(dir);
    char settings[600];
    snprintf(settings,sizeof(settings),"%s/cfb.ini",dir);
    write_text(settings,"controller_rumble = 0\n");
    init_sdl();
    Virtual v=attach_gamepad(1);
    CHECK(((Init)pad("scePadInit"))()==0);
    const int32_t p1=open_player(1);
    scan_for(300,p1);
    const uint8_t on[2]={200,100}, off[2]={0,0};
    rumbles=0;
    CHECK(((Vibrate)pad("scePadSetVibration"))(p1,on)==0);
    CHECK(rumbles==1);
    CHECK(((Vibrate)pad("scePadSetVibration"))(p1,off)==0);
    CHECK(rumbles==2);
    SDL_CloseJoystick(v.joystick);
    return 0;
}

static int run_scenario(const char *name, const char *dir) {
    int result=0;
    if (!strcmp(name,"valid")) result=scenario_valid(dir);
    else if (!strcmp(name,"env")) result=scenario_env(dir);
    else if (!strcmp(name,"rebind")) result=scenario_rebind(dir);
    else if (!strcmp(name,"saved")) result=scenario_saved(dir);
    else if (!strcmp(name,"saved_env")) result=scenario_saved_env(dir);
    else if (!strcmp(name,"legacy_rumble")) result=scenario_legacy_rumble(dir);
    else result=scenario_unmapped(name,dir);
    printf("scenario %s: %s (%d checks, %d failures)\n",name,failures ? "FAILED" : "ok",checks,failures);
    SDL_Quit();
    return result || failures ? 1 : 0;
}

/* Only a folder this test created inside the system temporary folder, never the source tree, is ever removed. */
static int safe_scenario_dir(const char *dir, const char *temp) {
    const size_t temp_len=strlen(temp);
    if (!*temp || strncmp(dir,temp,temp_len) || (dir[temp_len]!='/' && dir[temp_len]!='\\')) return 0;
    const char *leaf=dir+temp_len+1;
    if (strncmp(leaf,"cfb-pad-mapping-",16) || strchr(leaf,'/') || strchr(leaf,'\\') || strstr(leaf,"..")) return 0;
    if (!SDL_strncasecmp(dir,CFB_SOURCE_DIR,strlen(CFB_SOURCE_DIR))) return 0;
    return 1;
}
static void remove_scenario_files(const char *dir, const char *temp) {
    if (!safe_scenario_dir(dir,temp)) { printf("refusing to clean %s\n",dir); ++failures; return; }
    char path[700];
    snprintf(path,sizeof(path),"%s/gamecontrollerdb.txt",dir);
#ifdef _WIN32
    SetFileAttributesA(path,FILE_ATTRIBUTE_NORMAL);
#endif
    SDL_RemovePath(path);
    snprintf(path,sizeof(path),"%s/cfb.ini",dir);
    SDL_RemovePath(path);
    SDL_RemovePath(dir);
}

static void run_scenarios(const char *self) {
    static const char *const names[]={"missing","empty","malformed","directory","inaccessible","valid","env","rebind","saved","saved_env","legacy_rumble"};
    const char *temp=SDL_getenv("TEMP");
    if (!temp || !*temp) temp=SDL_getenv("TMPDIR");
    if (!temp || !*temp) temp="/tmp";
    for (size_t i=0;i<sizeof(names)/sizeof(*names);++i) {
#ifndef _WIN32
        if (!strcmp(names[i],"inaccessible")) continue;
#endif
        char dir[600];
        snprintf(dir,sizeof(dir),"%s/cfb-pad-mapping-%llu-%s",temp,(unsigned long long)SDL_GetPerformanceCounter(),names[i]);
        CHECK(safe_scenario_dir(dir,temp));
        CHECK(SDL_GetPathInfo(dir,NULL)==false);
        CHECK(SDL_CreateDirectory(dir));
        const char *args[]={self,"scenario",names[i],dir,NULL};
        SDL_Process *child=SDL_CreateProcess(args,false);
        CHECK(child!=NULL);
        int code=-1;
        if (child) {
            CHECK(SDL_WaitProcess(child,true,&code));
            SDL_DestroyProcess(child);
        }
        if (code!=0) printf("scenario %s exited with %d\n",names[i],code);
        CHECK(code==0);
        remove_scenario_files(dir,temp);
        CHECK(SDL_GetPathInfo(dir,NULL)==false);
    }
}

static void path_tests(void) {
    char out[64];
    CHECK(cfb_gamepad_db_path("user/cfb.ini",out,sizeof(out)) && !strcmp(out,"user/gamecontrollerdb.txt"));
    CHECK(cfb_gamepad_db_path("C:\\Games\\Catherine\\user\\cfb.ini",out,sizeof(out)) && !strcmp(out,"C:\\Games\\Catherine\\user\\gamecontrollerdb.txt"));
    CHECK(cfb_gamepad_db_path("C:/a\\user/cfb.ini",out,sizeof(out)) && !strcmp(out,"C:/a\\user/gamecontrollerdb.txt"));
    CHECK(cfb_gamepad_db_path("cfb.ini",out,sizeof(out)) && !strcmp(out,"gamecontrollerdb.txt"));
    CHECK(!cfb_gamepad_db_path("",out,sizeof(out)) && !out[0]);
    CHECK(!cfb_gamepad_db_path(NULL,out,sizeof(out)) && !out[0]);
    CHECK(!cfb_gamepad_db_path("user/cfb.ini",NULL,10));
    const char *full="user/gamecontrollerdb.txt";
    for (size_t size=0;size<=strlen(full)+2;++size) {
        char guarded[64];
        memset(guarded,'#',sizeof(guarded));
        const int ok=cfb_gamepad_db_path("user/cfb.ini",guarded,size);
        CHECK(ok==(size>=strlen(full)+1));
        for (size_t i=size;i<sizeof(guarded);++i) CHECK(guarded[i]=='#');
    }
    /* The runtime gets the launcher's settings file, <user>/cfb.ini, so the database is <user>/gamecontrollerdb.txt. */
    char *loader=(char *)SDL_LoadFile(CFB_SOURCE_DIR "/src/loader.c",NULL);
    CHECK(loader && strstr(loader,"snprintf(settings_file,sizeof(settings_file),\"%s/cfb.ini\",user_dir);"));
    CHECK(loader && strstr(loader,"runtime_pad_set_settings(settings_file);"));
    SDL_free(loader);
}

static void line_tests(void) {
    char line[400];
    CfbJoystickIdentity id={"Pad","030000005e040000d102000001000000",0x045e,0x02d1,false,false};
    cfb_unmapped_line(&id,line,sizeof(line));
    CHECK(!strcmp(line,"Runtime: joystick without a gamepad mapping: Pad (guid 030000005e040000d102000001000000, 045e:02d1, "
                       "gamepad mapping none); add a line for this GUID to gamecontrollerdb.txt in the user folder"));
    id.virtual_device=true; id.mapping_available=true;
    cfb_unmapped_line(&id,line,sizeof(line));
    CHECK(strstr(line,"045e:02d1, virtual, gamepad mapping unusable)"));
    id.vendor=id.product=0; id.name=NULL;
    cfb_unmapped_line(&id,line,sizeof(line));
    CHECK(strstr(line,"mapping: (guid 0300") && !strstr(line,"0000:0000") && !strstr(line,"(null)"));
    id.name="Bad\tName\nwith\rcontrols";
    cfb_unmapped_line(&id,line,sizeof(line));
    CHECK(!strpbrk(line,"\t\n\r") && strstr(line,"Bad Name with controls"));
    char tiny[24];
    cfb_unmapped_line(&id,tiny,sizeof(tiny));
    CHECK(strlen(tiny)<sizeof(tiny));

    CfbUnmappedSeen seen={0};
    CHECK(cfb_unmapped_first_sight(&seen,"a") && !cfb_unmapped_first_sight(&seen,"a") && cfb_unmapped_first_sight(&seen,"b"));
    CHECK(!cfb_unmapped_first_sight(&seen,NULL) && !cfb_unmapped_first_sight(NULL,"c"));
    int reported=0;
    for (int round=0;round<100;++round) {
        for (int i=0;i<CFB_UNMAPPED_SEEN*2;++i) {
            char guid[33];
            snprintf(guid,sizeof(guid),"%032d",i);
            reported+=cfb_unmapped_first_sight(&seen,guid);
        }
    }
    CHECK(reported==CFB_UNMAPPED_SEEN-2 && seen.count==CFB_UNMAPPED_SEEN);
}

/* The runtime never writes or fetches mappings and loads them once, before the first gamepad enumeration. */
static void source_tests(void) {
    char *src=(char *)SDL_LoadFile(CFB_SOURCE_DIR "/src/runtime_pad.c",NULL);
    CHECK(src!=NULL);
    if (!src) return;
    CHECK(!strstr(src,"SDL_SaveFile") && !strstr(src,"http") && !strstr(src,"SDL_SetGamepadMapping"));
    const char *refresh=strstr(src,"static void refresh_gamepads(void) {");
    const char *load=refresh ? strstr(refresh,"if (sdl_ready>0) load_user_gamepad_mappings();") : NULL;
    const char *enumerate=refresh ? strstr(refresh,"SDL_GetGamepads(&count)") : NULL;
    CHECK(load && enumerate && load<enumerate);
    int calls=0;
    for (const char *p=src;(p=strstr(p,"load_user_gamepad_mappings()"));++p) ++calls;
    CHECK(calls==1);
    CHECK(!strstr(src,"SDL_OpenJoystick"));
    SDL_free(src);
}

/* Defaults with no user file: layout, sticks, triggers, vibration and the keyboard's player 1. */
static void default_input_tests(void) {
    disable_physical_joysticks();
    runtime_pad_set_settings("");
    runtime_pad_set_log_sink(log_sink);
    if (!SDL_InitSubSystem(SDL_INIT_GAMEPAD)) { printf("SDL gamepad subsystem unavailable (%s)\n",SDL_GetError()); ++failures; return; }
    CHECK(((Init)pad("scePadInit"))()==0);
    const int32_t p1=open_player(1), p2=open_player(2);
    State s=read_state(p1);
    CHECK(s.connected==1 && s.buttons==0 && s.lx==128 && s.ly==128 && s.l2==0);
    CHECK(read_state(p2).connected==0);

    Virtual v=attach_gamepad(1);
    scan_for(400,p1);
    CHECK(lines_with("gamepad 1 connected","Virtual pad 1")==1 && lines_with("gamepad mappings","")==0);
    static const struct { int button; uint32_t ps; } layout[]={
        {SDL_GAMEPAD_BUTTON_SOUTH,BTN_CROSS}, {SDL_GAMEPAD_BUTTON_EAST,BTN_CIRCLE}, {SDL_GAMEPAD_BUTTON_WEST,BTN_SQUARE},
        {SDL_GAMEPAD_BUTTON_NORTH,BTN_TRIANGLE}, {SDL_GAMEPAD_BUTTON_START,BTN_OPTIONS},
        {SDL_GAMEPAD_BUTTON_LEFT_SHOULDER,0x400u}, {SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER,0x800u},
        {SDL_GAMEPAD_BUTTON_LEFT_STICK,0x2u}, {SDL_GAMEPAD_BUTTON_RIGHT_STICK,0x4u},
        {SDL_GAMEPAD_BUTTON_DPAD_UP,0x10u}, {SDL_GAMEPAD_BUTTON_DPAD_RIGHT,0x20u}, {SDL_GAMEPAD_BUTTON_DPAD_DOWN,0x40u},
        {SDL_GAMEPAD_BUTTON_DPAD_LEFT,0x80u},
    };
    for (size_t i=0;i<sizeof(layout)/sizeof(*layout);++i) {
        press(v,layout[i].button,true);
        CHECK(read_state(p1).buttons==layout[i].ps);
        press(v,layout[i].button,false);
    }
    press(v,SDL_GAMEPAD_BUTTON_BACK,true);
    CHECK(read_state(p1).buttons&0x100000u);
    press(v,SDL_GAMEPAD_BUTTON_BACK,false);

    static const int values[]={0,1000,3276,3277,5000,7849,16000,32767,-1000,-5000,-32768};
    for (size_t i=0;i<sizeof(values)/sizeof(*values);++i) {
        set_axis(v,SDL_GAMEPAD_AXIS_LEFTX,values[i]);
        set_axis(v,SDL_GAMEPAD_AXIS_RIGHTY,values[i]);
        s=read_state(p1);
        CHECK(s.lx==cfb_stick_axis((int16_t)values[i]) && s.ry==cfb_stick_axis((int16_t)values[i]) && s.ly==128 && s.rx==128);
    }
    set_axis(v,SDL_GAMEPAD_AXIS_LEFTX,0); set_axis(v,SDL_GAMEPAD_AXIS_RIGHTY,0);
    CHECK(read_state(p1).lx==128);
    CHECK(cfb_stick_axis(3000)==128 && cfb_stick_axis(5000)>128 && cfb_stick_axis(-5000)<128);

    /* What the interface probe attributes a direction to: the D-pad, or the stick past a quarter of its travel. */
    (void)runtime_pad_take_direction_sources();
    press(v,SDL_GAMEPAD_BUTTON_DPAD_DOWN,true);
    CHECK(read_state(p1).buttons==0x40u && runtime_pad_take_direction_sources()==0x40u<<CFB_PAD_SOURCE_DPAD);
    press(v,SDL_GAMEPAD_BUTTON_DPAD_DOWN,false);
    set_axis(v,SDL_GAMEPAD_AXIS_LEFTY,32767);
    CHECK(read_state(p1).buttons==0 && runtime_pad_take_direction_sources()==0x40u<<CFB_PAD_SOURCE_STICK);
    set_axis(v,SDL_GAMEPAD_AXIS_LEFTY,5000);
    read_state(p1);
    CHECK(runtime_pad_take_direction_sources()==0);
    set_axis(v,SDL_GAMEPAD_AXIS_LEFTY,0);

    /* The virtual joystick's trigger axis spans -32768..32767; SDL hands the runtime 0..32767. */
    SDL_Gamepad *g=SDL_GetGamepadFromID(v.id);
    CHECK(g!=NULL);
    bool seen_released_30=false, seen_pressed_31=false;
    int trigger_mismatches=0;
    for (int input=-32768;g && input<=32767;input+=input>-26000 && input<-23000 ? 1 : 97) {
        set_axis(v,SDL_GAMEPAD_AXIS_LEFT_TRIGGER,input);
        set_axis(v,SDL_GAMEPAD_AXIS_RIGHT_TRIGGER,input);
        const int16_t raw=SDL_GetGamepadAxis(g,SDL_GAMEPAD_AXIS_LEFT_TRIGGER);
        s=read_state(p1);
        const uint8_t expect=cfb_trigger_axis(raw);
        const bool pressed=expect>CFB_TRIGGER_PRESS;
        trigger_mismatches+=s.l2!=expect || s.r2!=expect || ((s.buttons&BTN_L2)!=0)!=pressed || ((s.buttons&BTN_R2)!=0)!=pressed;
        seen_released_30|=s.l2==30 && !(s.buttons&BTN_L2);
        seen_pressed_31|=s.l2==31 && (s.buttons&BTN_L2);
    }
    CHECK(trigger_mismatches==0 && seen_released_30 && seen_pressed_31);
    set_axis(v,SDL_GAMEPAD_AXIS_LEFT_TRIGGER,32767);
    s=read_state(p1);
    CHECK(s.l2==255 && (s.buttons&BTN_L2));
    set_axis(v,SDL_GAMEPAD_AXIS_LEFT_TRIGGER,-32768); set_axis(v,SDL_GAMEPAD_AXIS_RIGHT_TRIGGER,-32768);
    s=read_state(p1);
    CHECK(s.l2==0 && s.r2==0 && s.buttons==0);

    const uint8_t rumble[2]={200,100};
    rumbles=0;
    CHECK(((Vibrate)pad("scePadSetVibration"))(p1,rumble)==0);
    CHECK(((Vibrate)pad("scePadSetVibration"))(p2,rumble)==0);
    CHECK(rumbles==1);
    const uint8_t stronger[2]={255,255};  /* SDL drops a repeat of the request still playing */
    CHECK(((Vibrate)pad("scePadSetVibration"))(p1,stronger)==0);
    CHECK(rumbles==2);

    /* Gone: player 1 falls back to the keyboard; back: it takes slot 1 again. */
    detach(v);
    scan_for(300,p1);
    CHECK(lines_with("gamepad 1 disconnected","")==1 && read_state(p1).connected==1);
    v=attach_gamepad(1);
    scan_for(400,p1);
    CHECK(lines_with("gamepad 1 connected","Virtual pad 1")==2);
    CHECK(lines_with(UNMAPPED,"")==0);
    SDL_CloseJoystick(v.joystick);
    SDL_QuitSubSystem(SDL_INIT_GAMEPAD);
}

int main(int argc, char **argv) {
    if (argc>=4 && !strcmp(argv[1],"scenario")) return run_scenario(argv[2],argv[3]);
    /* Scenarios start from SDL's own environment: no user or developer overrides leak into them. */
    static const char *const cleared[]={"SDL_GAMECONTROLLERCONFIG","SDL_GAMECONTROLLERCONFIG_FILE","CFB_PAD_MAP","CFB_KEY_MAP",
                                        "CFB_PAD_FILE","CFB_PAD_RECORD","CFB_PAD_REPLAY"};
    for (size_t i=0;i<sizeof(cleared)/sizeof(*cleared);++i) {
        set_crt_env(cleared[i],"");
        SDL_unsetenv_unsafe(cleared[i]);
        SDL_UnsetEnvironmentVariable(SDL_GetEnvironment(),cleared[i]);
    }
    path_tests();
    line_tests();
    source_tests();
    default_input_tests();
    run_scenarios(argv[0]);
    printf("%s (%d checks, %d failures)\n",failures ? "pad tests FAILED" : "pad tests OK",checks,failures);
    return failures ? 1 : 0;
}
