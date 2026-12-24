/* Gamepad input without a window: SDL3 virtual joysticks (every physical joystick backend off) read through the
 * port's libScePad. The user gamecontrollerdb.txt is loaded once per process, so each mapping scenario runs in a fresh
 * child process of this executable with its own temporary folder. */
#include "runtime.h"
#include "cfb_pad_assign.h"
#include "cfb_pad_axes.h"
#include "cfb_pad_buttons.h"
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
#define CHECK_EQ(actual,expected,what) do { const long long found_=(long long)(actual), wanted_=(long long)(expected); ++checks; \
    if (found_!=wanted_) { ++failures; printf("FAIL line %d: %s: expected %lld, found %lld\n", __LINE__, what, wanted_, found_); } } while (0)


const char *runtime_symbol(const char *nid) { return nid; }
uintptr_t runtime_lookup(const RuntimeExport *table, size_t count, const char *nid) {
    for (size_t i=0;i<count;++i) if (!strcmp(nid,table[i].name)) return (uintptr_t)table[i].function;
    return 0;
}
static int logins[5]={0,1}; /* 1 once the player is logged in; player 1 from the start, as the user service keeps it */
void runtime_user_login(int player) { if (player>=1 && player<=4) logins[player]=1; }
int runtime_user_player(int32_t user) { return user>=1 && user<=4 ? user : 0; }
int cfbgpu_ui_captures_input(void) { return 0; }
static uint32_t (*overlay_buttons)(void);
void cfbgpu_choice_set_input(uint32_t (*buttons)(void)) { overlay_buttons=buttons; }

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
#define CHECK_LINES(a,b,expected) do { const int found_=lines_with(a,b); ++checks; if (found_!=(expected)) { ++failures; \
    printf("FAIL line %d: lines with \"%s\" and \"%s\": expected %d, found %d\n", __LINE__, a, b, (int)(expected), found_); } } while (0)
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
        CHECK_LINES(who,what,1);
    }
    for (int n=0;n<4;++n) {
        press(u[n],0,true);
        for (int m=0;m<4;++m) CHECK_EQ((read_state(handles[m]).buttons&BTN_CROSS)!=0,m==n,"Cross reaches only the pressed player");
        press(u[n],0,false);
    }

    /* Hot-unplug frees the slot; the override device then takes it, with its mapping's a:b1. */
    detach(u[1]);
    scan_for(600,p1);
    CHECK_LINES("gamepad 2 disconnected","",1);
    CHECK_LINES("gamepad 2 connected","USER OVERRIDE",1);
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

/* Nintendo Controls, Keyboard Player and Controller Assignment on virtual gamepads. */
static void write_ini(const char *dir, const char *text) {
    char path[700];
    snprintf(path,sizeof(path),"%s/cfb.ini",dir);
    write_text(path,text);
}
static int pad_rumbles[4];
static bool SDLCALL count_pad_rumble(void *userdata, Uint16 low, Uint16 high) {
    (void)low; (void)high;
    ++*(int *)userdata;
    return true;
}
static Virtual attach_model(const char *name, Uint16 vendor, Uint16 product, int index) {
    SDL_VirtualJoystickDesc desc;
    SDL_INIT_INTERFACE(&desc);
    desc.Rumble=count_pad_rumble;
    desc.userdata=&pad_rumbles[index];
    desc.type=SDL_JOYSTICK_TYPE_GAMEPAD;
    desc.naxes=SDL_GAMEPAD_AXIS_COUNT;
    desc.nbuttons=SDL_GAMEPAD_BUTTON_COUNT;
    desc.vendor_id=vendor;
    desc.product_id=product;
    desc.name=name;
    return attach_desc(&desc);
}
/* The player of the newest "gamepad N connected" line for the named controller, 0 when there is none. */
static int slot_of(const char *name) {
    for (int i=line_count-1;i>=0;--i) {
        int n=0;
        const char *at=strstr(lines[i],"gamepad ");
        if (at && sscanf(at,"gamepad %d connected:",&n)==1 && n>=1 && n<=4 && strstr(at,name)) return n;
    }
    return 0;
}
static void model_key_text(Virtual v, char text[17]) {
    const SDL_GUID guid=SDL_GetJoystickGUIDForID(v.id);
    cfb_pad_assign_key_text(cfb_pad_assign_key_from_guid(guid.data,sizeof(guid.data)),text);
}
static void assignment_ini(const char *dir, const char *extra, Virtual a, const char *request_a, Virtual b, const char *request_b) {
    char key_a[17], key_b[17], text[600];
    model_key_text(a,key_a);
    model_key_text(b,key_b);
    if (key_a[0]==key_b[0] && !strcmp(key_a,key_b)) snprintf(text,sizeof(text),"controller_assignments = %s:%s\n%s",key_a,request_a,extra);
    else snprintf(text,sizeof(text),"controller_assignments = %s:%s,%s:%s\n%s",key_a,request_a,key_b,request_b,extra);
    write_ini(dir,text);
}
/* The four face buttons through the runtime: as SDL names them by position, or traded in pairs by Nintendo Controls. */
static void check_faces(Virtual v, int32_t handle, bool nintendo) {
    static const struct { int button; uint32_t plain, traded; } faces[]={
        {SDL_GAMEPAD_BUTTON_SOUTH,BTN_CROSS,BTN_CIRCLE}, {SDL_GAMEPAD_BUTTON_EAST,BTN_CIRCLE,BTN_CROSS},
        {SDL_GAMEPAD_BUTTON_WEST,BTN_SQUARE,BTN_TRIANGLE}, {SDL_GAMEPAD_BUTTON_NORTH,BTN_TRIANGLE,BTN_SQUARE},
    };
    for (size_t i=0;i<sizeof(faces)/sizeof(*faces);++i) {
        press(v,faces[i].button,true);
        CHECK(read_state(handle).buttons==(nintendo ? faces[i].traded : faces[i].plain));
        press(v,faces[i].button,false);
    }
    CHECK(read_state(handle).buttons==0);
}

/* On: the same positional swap for every vendor and for Steam Input's virtual pad, applied once; other buttons stay. */
static int scenario_nintendo(const char *dir) {
    scenario_start(dir);
    write_ini(dir,"nintendo_controls = 1\n");
    init_sdl();
    Virtual xbox=attach_model("Pad Xbox",0x045e,0x0b12,0), pro=attach_model("Pad Switch Pro",0x057e,0x2009,1);
    Virtual steam=attach_model("Pad Steam Virtual",0x28de,0x11ff,2);
    CHECK(((Init)pad("scePadInit"))()==0);
    const int32_t p1=open_player(1);
    open_player(2);
    open_player(3);
    scan_for(700,p1);
    CHECK(lines_with("Nintendo Controls: on","")==1 && lines_with("Nintendo Controls: off","")==0);
    const int sx=slot_of("Pad Xbox"), sp=slot_of("Pad Switch Pro"), ss=slot_of("Pad Steam Virtual");
    CHECK(sx>0 && sp>0 && ss>0 && sx!=sp && sx!=ss && sp!=ss);
    CHECK(lines_with("connected: Pad Switch Pro","057e:2009")==1);
    CHECK(lines_with("connected: Pad Steam Virtual","Steam Input virtual gamepad")==1);
    check_faces(xbox,sx,true);
    check_faces(pro,sp,true);
    check_faces(steam,ss,true);
    static const struct { int button; uint32_t ps; } unchanged[]={
        {SDL_GAMEPAD_BUTTON_START,BTN_OPTIONS}, {SDL_GAMEPAD_BUTTON_LEFT_SHOULDER,BTN_L1}, {SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER,BTN_R1},
        {SDL_GAMEPAD_BUTTON_LEFT_STICK,BTN_L3}, {SDL_GAMEPAD_BUTTON_RIGHT_STICK,BTN_R3}, {SDL_GAMEPAD_BUTTON_DPAD_UP,BTN_UP},
        {SDL_GAMEPAD_BUTTON_DPAD_RIGHT,BTN_RIGHT}, {SDL_GAMEPAD_BUTTON_DPAD_DOWN,BTN_DOWN}, {SDL_GAMEPAD_BUTTON_DPAD_LEFT,BTN_LEFT},
    };
    for (size_t i=0;i<sizeof(unchanged)/sizeof(*unchanged);++i) {
        press(pro,unchanged[i].button,true);
        CHECK(read_state(sp).buttons==unchanged[i].ps);
        press(pro,unchanged[i].button,false);
    }
    set_axis(pro,SDL_GAMEPAD_AXIS_LEFT_TRIGGER,32767);
    set_axis(pro,SDL_GAMEPAD_AXIS_RIGHT_TRIGGER,32767);
    State s=read_state(sp);
    CHECK(s.l2==255 && s.r2==255 && s.buttons==(BTN_L2|BTN_R2));
    set_axis(pro,SDL_GAMEPAD_AXIS_LEFT_TRIGGER,-32768);
    set_axis(pro,SDL_GAMEPAD_AXIS_RIGHT_TRIGGER,-32768);
    CHECK(read_state(sp).buttons==0);
    SDL_CloseJoystick(xbox.joystick); SDL_CloseJoystick(pro.joystick); SDL_CloseJoystick(steam.joystick);
    return 0;
}

/* A binding or CFB_PAD_MAP choice for a face button is never traded again; the built-in positions still are. */
static int scenario_nintendo_custom(const char *dir) {
    scenario_start(dir);
    write_ini(dir,"nintendo_controls = 1\npad_cross = b\n");
    CHECK(set_crt_env("CFB_PAD_MAP","square=a")==0);
    init_sdl();
    Virtual v=attach_model("Pad Custom",0x045e,0x0b12,0);
    CHECK(((Init)pad("scePadInit"))()==0);
    const int32_t p1=open_player(1);
    scan_for(300,p1);
    press(v,SDL_GAMEPAD_BUTTON_SOUTH,true);
    CHECK(read_state(p1).buttons==BTN_SQUARE);
    press(v,SDL_GAMEPAD_BUTTON_SOUTH,false);
    press(v,SDL_GAMEPAD_BUTTON_EAST,true);
    CHECK(read_state(p1).buttons==BTN_CROSS);
    press(v,SDL_GAMEPAD_BUTTON_EAST,false);
    press(v,SDL_GAMEPAD_BUTTON_WEST,true);
    CHECK(read_state(p1).buttons==0);
    press(v,SDL_GAMEPAD_BUTTON_WEST,false);
    press(v,SDL_GAMEPAD_BUTTON_NORTH,true);
    CHECK(read_state(p1).buttons==BTN_SQUARE);
    press(v,SDL_GAMEPAD_BUTTON_NORTH,false);
    SDL_CloseJoystick(v.joystick);
    return 0;
}

/* The port's own lists confirm with the button the game confirms with, so Nintendo Controls reaches them too. */
static int scenario_nintendo_lists(const char *dir) {
    scenario_start(dir);
    write_ini(dir,"nintendo_controls = on\n");
    init_sdl();
    Virtual v=attach_model("Pad Lists",0x057e,0x2009,0);
    CHECK(((Init)pad("scePadInit"))()==0);
    const int32_t p1=open_player(1);
    scan_for(300,p1);
    CHECK(overlay_buttons!=NULL);
    if (overlay_buttons) {
        press(v,SDL_GAMEPAD_BUTTON_EAST,true);
        CHECK((overlay_buttons()&(BTN_CROSS|BTN_CIRCLE))==BTN_CROSS);
        press(v,SDL_GAMEPAD_BUTTON_EAST,false);
        press(v,SDL_GAMEPAD_BUTTON_SOUTH,true);
        CHECK((overlay_buttons()&(BTN_CROSS|BTN_CIRCLE))==BTN_CIRCLE);
        press(v,SDL_GAMEPAD_BUTTON_SOUTH,false);
    }
    SDL_CloseJoystick(v.joystick);
    return 0;
}

/* Off by default and for any value that is not a yes: nothing moves. */
static int scenario_nintendo_off(const char *dir) {
    scenario_start(dir);
    write_ini(dir,"nintendo_controls = maybe\n");
    init_sdl();
    Virtual v=attach_model("Pad Off",0x057e,0x2009,0);
    CHECK(((Init)pad("scePadInit"))()==0);
    const int32_t p1=open_player(1);
    scan_for(300,p1);
    CHECK(lines_with("Nintendo Controls: off","")==1);
    check_faces(v,p1,false);
    SDL_CloseJoystick(v.joystick);
    return 0;
}

/* ZL and ZR that a mapping reports as buttons (a Nintendo layout in a user gamecontrollerdb.txt) are full triggers. */
static int scenario_digital_triggers(const char *dir) {
    scenario_start(dir);
    write_ini(dir,"nintendo_controls = 1\n");
    init_sdl();
    Virtual v=attach_unmapped_named("Pad Digital ZL ZR",0x057e,0x2009);
    char line[700], guid[33];
    guid_text(v.id,guid);
    snprintf(line,sizeof(line),"%s,Pad Digital ZL ZR,a:b0,b:b1,x:b2,y:b3,leftshoulder:b4,rightshoulder:b5,lefttrigger:b6,righttrigger:b7,"
             "back:b8,start:b9,leftx:a0,lefty:a1,rightx:a2,righty:a3,platform:%s,\n",guid,SDL_GetPlatform());
    write_text(db_path,line);
    CHECK(((Init)pad("scePadInit"))()==0);
    const int32_t p1=open_player(1);
    scan_for(500,p1);
    CHECK(SDL_IsGamepad(v.id) && lines_with("gamepad 1 connected","Pad Digital ZL ZR")==1);
    press(v,6,true);
    State s=read_state(p1);
    CHECK(s.l2==255 && s.r2==0 && s.buttons==BTN_L2);
    press(v,6,false);
    press(v,7,true);
    s=read_state(p1);
    CHECK(s.r2==255 && s.l2==0 && s.buttons==BTN_R2);
    press(v,7,false);
    CHECK(read_state(p1).buttons==0);
    press(v,0,true);
    CHECK(read_state(p1).buttons==BTN_CIRCLE);
    press(v,0,false);
    SDL_CloseJoystick(v.joystick);
    return 0;
}

/* Explicit players: each model plays the player it was given, whatever order SDL lists them in. */
static int scenario_assign_explicit(const char *dir) {
    scenario_start(dir);
    init_sdl();
    Virtual a=attach_model("Pad A",0x045e,0x0b01,0), b=attach_model("Pad B",0x057e,0x2009,1);
    assignment_ini(dir,"",a,"player2",b,"player1");
    CHECK(((Init)pad("scePadInit"))()==0);
    const int32_t p1=open_player(1), p2=open_player(2);
    scan_for(700,p1);
    CHECK(lines_with("Controller Assignment: 2 saved","")==1);
    CHECK(slot_of("Pad A")==2 && slot_of("Pad B")==1);
    CHECK(lines_with("connected: Pad A","Controller Assignment: Player 2")==1 && lines_with("connected: Pad B","Controller Assignment: Player 1")==1);
    press(a,SDL_GAMEPAD_BUTTON_SOUTH,true);
    CHECK(read_state(p2).buttons==BTN_CROSS && read_state(p1).buttons==0);
    press(a,SDL_GAMEPAD_BUTTON_SOUTH,false);
    press(b,SDL_GAMEPAD_BUTTON_EAST,true);
    CHECK(read_state(p1).buttons==BTN_CIRCLE && read_state(p2).buttons==0);
    press(b,SDL_GAMEPAD_BUTTON_EAST,false);
    CHECK(logins[1]>=1 && logins[2]>=1);
    SDL_CloseJoystick(a.joystick); SDL_CloseJoystick(b.joystick);
    return 0;
}

/* Disabled leaves the model out, once in the log, and the other controller plays Player 1. */
static int scenario_assign_disabled(const char *dir) {
    scenario_start(dir);
    init_sdl();
    Virtual a=attach_model("Pad A",0x045e,0x0b01,0), b=attach_model("Pad B",0x057e,0x2009,1);
    assignment_ini(dir,"",a,"disabled",b,"auto");
    CHECK(((Init)pad("scePadInit"))()==0);
    const int32_t p1=open_player(1), p2=open_player(2);
    scan_for(1200,p1);
    CHECK(slot_of("Pad A")==0 && slot_of("Pad B")==1);
    CHECK(lines_with("disabled by Controller Assignment","Pad A")==1);
    press(a,SDL_GAMEPAD_BUTTON_SOUTH,true);
    CHECK(read_state(p1).buttons==0 && read_state(p2).buttons==0);
    press(a,SDL_GAMEPAD_BUTTON_SOUTH,false);
    press(b,SDL_GAMEPAD_BUTTON_SOUTH,true);
    CHECK(read_state(p1).buttons==BTN_CROSS);
    press(b,SDL_GAMEPAD_BUTTON_SOUTH,false);
    SDL_CloseJoystick(a.joystick); SDL_CloseJoystick(b.joystick);
    return 0;
}

/* Two models ask for Player 1: the first detected keeps it, the other takes the free player, and the log says why. */
static int scenario_assign_conflict(const char *dir) {
    scenario_start(dir);
    init_sdl();
    Virtual a=attach_model("Pad A",0x045e,0x0b01,0), b=attach_model("Pad B",0x057e,0x2009,1);
    assignment_ini(dir,"",a,"player1",b,"player1");
    CHECK(((Init)pad("scePadInit"))()==0);
    const int32_t p1=open_player(1);
    open_player(2);
    scan_for(700,p1);
    CHECK(slot_of("Pad A")==1 && slot_of("Pad B")==2);
    CHECK(lines_with("connected: Pad B","Player 1 is kept by gamepad 1, using Player 2")==1);
    SDL_CloseJoystick(a.joystick); SDL_CloseJoystick(b.joystick);
    return 0;
}

/* Identical controllers share one model: a player goes to the first one detected, the other stays Auto. */
static int scenario_assign_identical(const char *dir) {
    scenario_start(dir);
    init_sdl();
    Virtual first=attach_model("Pad Twin",0x045e,0x0b01,0), second=attach_model("Pad Twin",0x045e,0x0b01,1);
    assignment_ini(dir,"",first,"player2",second,"player2");
    CHECK(((Init)pad("scePadInit"))()==0);
    const int32_t p1=open_player(1), p2=open_player(2);
    scan_for(700,p1);
    CHECK(lines_with("connected: Pad Twin","")==2);
    press(first,SDL_GAMEPAD_BUTTON_SOUTH,true);
    CHECK(read_state(p2).buttons==BTN_CROSS && read_state(p1).buttons==0);
    press(first,SDL_GAMEPAD_BUTTON_SOUTH,false);
    press(second,SDL_GAMEPAD_BUTTON_SOUTH,true);
    CHECK(read_state(p1).buttons==BTN_CROSS && read_state(p2).buttons==0);
    press(second,SDL_GAMEPAD_BUTTON_SOUTH,false);
    SDL_CloseJoystick(first.joystick); SDL_CloseJoystick(second.joystick);
    return 0;
}

/* Disconnect releases everything and rumble stays with its own controller; the other player does not move on a
 * reconnect, and nobody is logged in a second time. */
static int scenario_hotplug(const char *dir) {
    scenario_start(dir);
    init_sdl();
    Virtual a=attach_model("Pad A",0x045e,0x0b01,0), b=attach_model("Pad B",0x054c,0x09cc,1);
    CHECK(((Init)pad("scePadInit"))()==0);
    const int32_t p1=open_player(1), p2=open_player(2);
    scan_for(700,p1);
    CHECK(slot_of("Pad A")==1 && slot_of("Pad B")==2 && logins[1]==1 && logins[2]==1 && logins[3]==0);

    const uint8_t on[2]={200,100};
    CHECK(((Vibrate)pad("scePadSetVibration"))(p2,on)==0);
    CHECK(pad_rumbles[0]==0 && pad_rumbles[1]==1);

    press(b,SDL_GAMEPAD_BUTTON_SOUTH,true);
    set_axis(b,SDL_GAMEPAD_AXIS_LEFT_TRIGGER,32767);
    set_axis(b,SDL_GAMEPAD_AXIS_LEFTX,32767);
    State s=read_state(p2);
    CHECK((s.buttons&BTN_CROSS) && s.l2==255 && s.lx>200);
    detach(b);
    scan_for(500,p1);
    s=read_state(p2);
    CHECK(lines_with("gamepad 2 disconnected","")==1);
    CHECK(s.buttons==0 && s.l2==0 && s.r2==0 && s.lx==128 && s.ly==128 && s.connected==0);

    press(a,SDL_GAMEPAD_BUTTON_EAST,true);
    CHECK(read_state(p1).buttons==BTN_CIRCLE);
    press(a,SDL_GAMEPAD_BUTTON_EAST,false);

    b=attach_model("Pad B",0x054c,0x09cc,1);
    scan_for(700,p1);
    CHECK(slot_of("Pad B")==2 && lines_with("connected: Pad B","")==2 && lines_with("connected: Pad A","")==1);
    CHECK(logins[1]==1 && logins[2]==1 && logins[3]==0 && logins[4]==0);
    press(b,SDL_GAMEPAD_BUTTON_WEST,true);
    CHECK(read_state(p2).buttons==BTN_SQUARE && read_state(p1).buttons==0);
    press(b,SDL_GAMEPAD_BUTTON_WEST,false);
    SDL_CloseJoystick(a.joystick); SDL_CloseJoystick(b.joystick);
    return 0;
}

/* Devices keep SDL's enumeration order, whatever each one's own player index; a device beyond the fourth waits, never
 * takes a player in use and takes a freed one, and the others stay where they are. */
static int scenario_assign_order(const char *dir) {
    scenario_start(dir);
    init_sdl();
    static const char *const names[]={"Pad 1","Pad 2","Pad 3","Pad 4","Pad 5","Pad 6"};
    Virtual v[6];
    for (int n=0;n<5;++n) v[n]=attach_model(names[n],0x045e,(Uint16)(0x0b01+n),n&1);
    CHECK(((Init)pad("scePadInit"))()==0);
    const int32_t p1=open_player(1);
    scan_for(900,p1);
    for (int n=0;n<4;++n) CHECK_EQ(slot_of(names[n]),n+1,names[n]);
    CHECK_EQ(slot_of(names[4]),0,"the fifth controller has no player");
    CHECK_LINES("has no free player","Pad 5",1);

    detach(v[1]);
    scan_for(700,p1);
    CHECK_EQ(slot_of(names[4]),2,"the waiting controller takes the freed player");
    for (int n=0;n<4;++n) if (n!=1) CHECK_LINES("connected: ",names[n],1);

    v[5]=attach_model(names[5],0x045e,0x0b06,1);
    scan_for(700,p1);
    CHECK_EQ(slot_of(names[5]),0,"a late controller takes no player in use");
    CHECK_LINES("connected: ",names[5],0);
    for (int n=0;n<5;++n) if (n!=1) CHECK_LINES("connected: ",names[n],1);
    for (int n=0;n<6;++n) if (n!=1) SDL_CloseJoystick(v[n].joystick);
    return 0;
}

/* Keyboard Player 2: the keyboard's player exists from the start, a controller takes Player 1 and a second one shares
 * Player 2 with the keyboard instead of taking a player the game does not use. */
static int scenario_keyboard_two(const char *dir) {
    scenario_start(dir);
    write_ini(dir,"keyboard_player = 2\n");
    init_sdl();
    CHECK(((Init)pad("scePadInit"))()==0);
    const int32_t p1=open_player(1), p2=open_player(2);
    scan_for(300,p1);
    CHECK(lines_with("Keyboard Player: 2","")==1 && read_state(p1).connected==1 && read_state(p2).connected==1);
    CHECK_EQ(logins[1],1,"Player 1 is logged in from the start");
    CHECK_EQ(logins[2],1,"the keyboard's Player 2 is logged in without a controller");
    Virtual a=attach_model("Pad A",0x045e,0x0b01,0);
    scan_for(500,p1);
    CHECK_EQ(slot_of("Pad A"),1,"the first controller takes Player 1");
    CHECK(logins[1]==1 && logins[2]==1);
    Virtual b=attach_model("Pad B",0x057e,0x2009,1);
    scan_for(500,p1);
    CHECK(slot_of("Pad B")==2 && logins[3]==0 && logins[4]==0);
    press(b,SDL_GAMEPAD_BUTTON_SOUTH,true);
    CHECK(read_state(p2).buttons==BTN_CROSS && read_state(p1).buttons==0);
    press(b,SDL_GAMEPAD_BUTTON_SOUTH,false);
    SDL_CloseJoystick(a.joystick); SDL_CloseJoystick(b.joystick);
    return 0;
}

/* Keyboard Player Disabled: no second player appears and Player 1 stays connected for a controller. */
static int scenario_keyboard_disabled(const char *dir) {
    scenario_start(dir);
    write_ini(dir,"keyboard_player = disabled\n");
    init_sdl();
    CHECK(((Init)pad("scePadInit"))()==0);
    const int32_t p1=open_player(1), p2=open_player(2);
    scan_for(300,p1);
    CHECK(lines_with("Keyboard Player: disabled","")==1 && read_state(p1).connected==1 && read_state(p2).connected==0);
    CHECK_EQ(logins[1],1,"Player 1 is logged in from the start");
    CHECK_EQ(logins[2],0,"Disabled adds no player");
    Virtual a=attach_model("Pad A",0x045e,0x0b01,0);
    scan_for(500,p1);
    CHECK_EQ(logins[2],0,"a controller on Player 1 adds no player");
    press(a,SDL_GAMEPAD_BUTTON_SOUTH,true);
    CHECK(slot_of("Pad A")==1 && read_state(p1).buttons==BTN_CROSS);
    press(a,SDL_GAMEPAD_BUTTON_SOUTH,false);
    SDL_CloseJoystick(a.joystick);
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
    else if (!strcmp(name,"nintendo")) result=scenario_nintendo(dir);
    else if (!strcmp(name,"nintendo_custom")) result=scenario_nintendo_custom(dir);
    else if (!strcmp(name,"nintendo_lists")) result=scenario_nintendo_lists(dir);
    else if (!strcmp(name,"nintendo_off")) result=scenario_nintendo_off(dir);
    else if (!strcmp(name,"digital_triggers")) result=scenario_digital_triggers(dir);
    else if (!strcmp(name,"assign_explicit")) result=scenario_assign_explicit(dir);
    else if (!strcmp(name,"assign_disabled")) result=scenario_assign_disabled(dir);
    else if (!strcmp(name,"assign_conflict")) result=scenario_assign_conflict(dir);
    else if (!strcmp(name,"assign_identical")) result=scenario_assign_identical(dir);
    else if (!strcmp(name,"hotplug")) result=scenario_hotplug(dir);
    else if (!strcmp(name,"assign_order")) result=scenario_assign_order(dir);
    else if (!strcmp(name,"keyboard_two")) result=scenario_keyboard_two(dir);
    else if (!strcmp(name,"keyboard_disabled")) result=scenario_keyboard_disabled(dir);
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
    static const char *const names[]={"missing","empty","malformed","directory","inaccessible","valid","env","rebind","saved","saved_env","legacy_rumble","nintendo","nintendo_custom","nintendo_lists","nintendo_off",
                                       "digital_triggers","assign_explicit","assign_disabled","assign_conflict","assign_identical","hotplug",
                                       "assign_order","keyboard_two","keyboard_disabled"};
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
            const Uint64 deadline=SDL_GetTicks()+30000;
            bool exited;
            while (!(exited=SDL_WaitProcess(child,false,&code)) && SDL_GetTicks()<deadline) SDL_Delay(10);
            if (!exited) {
                SDL_KillProcess(child,true);
                SDL_WaitProcess(child,true,NULL);
            }
            CHECK(exited);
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
    int swaps=0, applications=0;
    for (const char *p=src;(p=strstr(p,"cfb_pad_face_button("));++p) ++swaps;
    for (const char *p=src;(p=strstr(p,"pad_button(&pad_map.entries[i])"));++p) ++applications;
    CHECK(swaps==1 && applications==2);
    CHECK(!strstr(src,"0x057e") && !strstr(src,"USE_BUTTON_LABELS"));
    CHECK(strstr(src,"(CfbPadDevice){ids[j],device_identity(ids[j]),-1}"));
    SDL_free(src);
    char *services=(char *)SDL_LoadFile(CFB_SOURCE_DIR "/src/runtime_services.c",NULL);
    CHECK(services && strstr(services,"static unsigned logged_in=1;"));
    SDL_free(services);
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
    CHECK(lines_with("Keyboard Player: 1, Nintendo Controls: off, Controller Assignment: 0 saved","")==1 && logins[1]==1 && logins[2]==0);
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
