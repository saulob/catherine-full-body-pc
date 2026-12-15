/* Nintendo Controls, Keyboard Player and Controller Assignment without SDL: the pure face swap, the saved list, how
 * identical controllers resolve, which player each controller takes and the telemetry lines. The runtime that applies
 * them to real SDL gamepads is in pad_tests.c. */
#include "cfb_keyboard_player.h"
#include "cfb_pad_assign.h"
#include "cfb_pad_face.h"
#include "cfb_pad_owner.h"
#include <stdio.h>
#include <string.h>

static int checks, failures;
#define CHECK(condition) do { ++checks; if (!(condition)) { ++failures; printf("FAIL line %d: %s\n", __LINE__, #condition); } } while (0)

static void face_swap(void) {
    const uint32_t faces[]={BTN_CROSS,BTN_CIRCLE,BTN_SQUARE,BTN_TRIANGLE};
    const uint32_t partners[]={BTN_CIRCLE,BTN_CROSS,BTN_TRIANGLE,BTN_SQUARE};
    for (int i=0;i<4;++i) {
        CHECK(cfb_pad_face_button(0,faces[i])==faces[i]);
        CHECK(cfb_pad_face_button(1,faces[i])==partners[i]);
        CHECK(cfb_pad_face_button(1,cfb_pad_face_button(1,faces[i]))==faces[i]);
    }
    const uint32_t others[]={BTN_L1,BTN_R1,BTN_L2,BTN_R2,BTN_L3,BTN_R3,BTN_OPTIONS,BTN_TOUCHPAD,BTN_UP,BTN_DOWN,BTN_LEFT,BTN_RIGHT};
    for (size_t i=0;i<sizeof(others)/sizeof(*others);++i) {
        CHECK(cfb_pad_face_button(1,others[i])==others[i]);
        CHECK(cfb_pad_face_bits(1,others[i]|BTN_CROSS)==(others[i]|BTN_CIRCLE));
    }
    for (uint32_t mask=0;mask<16;++mask) {
        const uint32_t held=(mask&1 ? BTN_CROSS : 0)|(mask&2 ? BTN_CIRCLE : 0)|(mask&4 ? BTN_SQUARE : 0)|(mask&8 ? BTN_TRIANGLE : 0);
        CHECK(cfb_pad_face_bits(0,held)==held);
        CHECK(cfb_pad_face_bits(1,cfb_pad_face_bits(1,held))==held);
    }
}

static void keyboard_player(void) {
    CHECK(cfb_keyboard_player_from_name("1")==CFB_KEYBOARD_PLAYER_1 && cfb_keyboard_player_from_name("2")==CFB_KEYBOARD_PLAYER_2);
    CHECK(cfb_keyboard_player_from_name("Disabled")==CFB_KEYBOARD_PLAYER_DISABLED);
    const char *invalid[]={"","0","3","auto","off","player1","Player 1","1 "};
    for (size_t i=0;i<sizeof(invalid)/sizeof(*invalid);++i) CHECK(cfb_keyboard_player_from_name(invalid[i])==-1);
    CHECK(cfb_keyboard_player_from_name(NULL)==-1);
    CHECK(cfb_keyboard_player_slot(CFB_KEYBOARD_PLAYER_1)==0 && cfb_keyboard_player_slot(CFB_KEYBOARD_PLAYER_2)==1 &&
          cfb_keyboard_player_slot(CFB_KEYBOARD_PLAYER_DISABLED)==-1);
    CHECK(cfb_keyboard_player_reserved_slot(CFB_KEYBOARD_PLAYER_1)==-1 && cfb_keyboard_player_reserved_slot(CFB_KEYBOARD_PLAYER_2)==1 &&
          cfb_keyboard_player_reserved_slot(CFB_KEYBOARD_PLAYER_DISABLED)==-1);
    CHECK(!strcmp(cfb_keyboard_player_name(99),"1") && !strcmp(cfb_keyboard_player_label(-3),"Player 1"));
    for (int setting=0;setting<CFB_KEYBOARD_PLAYER_COUNT;++setting)
        CHECK(cfb_keyboard_player_from_name(cfb_keyboard_player_name(setting))==setting && cfb_keyboard_player_label(setting)[0]);
}

static void saved_list(void) {
    CfbPadRequests list;
    CHECK(cfb_pad_assign_parse("",&list) && list.count==0);
    CHECK(cfb_pad_assign_parse("00000000000000aa:player1,00000000000000bb:Disabled",&list) && list.count==2);
    CHECK(cfb_pad_assign_lookup(&list,0xaa)==1 && cfb_pad_assign_lookup(&list,0xbb)==CFB_PAD_REQUEST_DISABLED &&
          cfb_pad_assign_lookup(&list,0xcc)==CFB_PAD_REQUEST_AUTO);
    char text[200];
    CHECK(cfb_pad_assign_format(&list,text,sizeof(text))>0 && !strcmp(text,"00000000000000aa:player1,00000000000000bb:disabled"));
    CfbPadRequests again;
    CHECK(cfb_pad_assign_parse(text,&again) && again.count==2 && cfb_pad_assign_lookup(&again,0xaa)==1);

    /* Unusable entries are skipped and the usable ones still apply. */
    CHECK(!cfb_pad_assign_parse("garbage,00000000000000aa:player2,zz:player1,00000000000000bb:player9,00000000000000aa:player1",&list));
    CHECK(list.count==1 && cfb_pad_assign_lookup(&list,0xaa)==2);
    CHECK(!cfb_pad_assign_parse("00000000000000aa:auto",&list) && list.count==0);
    CHECK(!cfb_pad_assign_parse("0000000000000000:player1",&list) && list.count==0);

    memset(&list,0,sizeof(list));
    CHECK(cfb_pad_assign_set(&list,1,2) && cfb_pad_assign_set(&list,2,CFB_PAD_REQUEST_DISABLED) && list.count==2);
    CHECK(cfb_pad_assign_set(&list,1,CFB_PAD_REQUEST_AUTO) && list.count==1 && cfb_pad_assign_lookup(&list,1)==CFB_PAD_REQUEST_AUTO);
    CHECK(cfb_pad_assign_set(&list,99,CFB_PAD_REQUEST_AUTO) && list.count==1);
    for (uint64_t key=100;list.count<CFB_PAD_ASSIGN_MAX;++key) CHECK(cfb_pad_assign_set(&list,key,1));
    CHECK(!cfb_pad_assign_set(&list,5000,1) && list.count==CFB_PAD_ASSIGN_MAX);
    CHECK(cfb_pad_assign_set(&list,100,2) && cfb_pad_assign_lookup(&list,100)==2);

    CHECK(!strcmp(cfb_pad_request_label(CFB_PAD_REQUEST_AUTO),"Auto (Default)") && !strcmp(cfb_pad_request_label(2),"Player 2") &&
          !strcmp(cfb_pad_request_label(CFB_PAD_REQUEST_DISABLED),"Disabled"));
    const uint8_t a[16]={1,2,3},b[16]={1,2,4};
    CHECK(cfb_pad_assign_key_from_guid(a,16)==cfb_pad_assign_key_from_guid(a,16) &&
          cfb_pad_assign_key_from_guid(a,16)!=cfb_pad_assign_key_from_guid(b,16) && cfb_pad_assign_key_from_guid(a,16)!=0);
}

/* Identical controllers share one key: Disabled covers all, a player goes to the first, the others stay Auto. */
static void identical_models(void) {
    CfbPadRequests list;
    memset(&list,0,sizeof(list));
    cfb_pad_assign_set(&list,7,2);
    cfb_pad_assign_set(&list,9,CFB_PAD_REQUEST_DISABLED);
    const uint64_t keys[]={7,8,7,9,9};
    int resolved[5];
    cfb_pad_assign_resolve(&list,keys,5,resolved);
    CHECK(resolved[0]==2 && resolved[1]==CFB_PAD_REQUEST_AUTO && resolved[2]==CFB_PAD_REQUEST_AUTO);
    CHECK(resolved[3]==CFB_PAD_REQUEST_DISABLED && resolved[4]==CFB_PAD_REQUEST_DISABLED);
}

static CfbPadDevice device(uint32_t instance, uint64_t identity) { return (CfbPadDevice){instance,identity,-1}; }
static int slot_in(const CfbPadArrangement *plan, uint32_t instance) {
    for (size_t i=0;i<plan->assigned_count;++i) if (plan->assigned[i].device.instance==instance) return plan->assigned[i].slot;
    return -1;
}

static void auto_players(void) {
    CfbPadOwners owners;
    cfb_pad_owners_init(&owners);
    cfb_pad_owners_limit(&owners,CFB_LOCAL_PLAYERS);
    const CfbPadDevice devices[4]={device(1,11),device(2,22),device(3,33),device(4,44)};
    CfbPadArrangement plan;
    cfb_pad_owners_arrange(&owners,devices,NULL,4,&plan);
    CHECK(plan.assigned_count==4 && slot_in(&plan,1)==0 && slot_in(&plan,2)==1 && slot_in(&plan,3)==2 && slot_in(&plan,4)==3);
    CHECK(cfb_pad_owners_free_slot(&owners)==-1);

    /* Nobody else moves when one controller leaves and a new one arrives. */
    cfb_pad_owners_release(&owners,0);
    const CfbPadDevice later[4]={device(2,22),device(3,33),device(4,44),device(5,55)};
    cfb_pad_owners_arrange(&owners,later,NULL,4,&plan);
    CHECK(plan.assigned_count==1 && slot_in(&plan,5)==0 && cfb_pad_owners_slot_of(&owners,2)==1 &&
          cfb_pad_owners_slot_of(&owners,3)==2 && cfb_pad_owners_slot_of(&owners,4)==3);

    /* A returning controller takes its own player back, not the free one a stranger would get. */
    cfb_pad_owners_release(&owners,1);
    cfb_pad_owners_release(&owners,2);
    const CfbPadDevice returning[4]={device(5,55),device(30,33),device(4,44),device(20,22)};
    cfb_pad_owners_arrange(&owners,returning,NULL,4,&plan);
    CHECK(slot_in(&plan,20)==1 && slot_in(&plan,30)==2);
}

static void reserved_keyboard_slot(void) {
    CfbPadOwners owners;
    cfb_pad_owners_init(&owners);
    cfb_pad_owners_limit(&owners,CFB_LOCAL_PLAYERS);
    cfb_pad_owners_reserve(&owners,cfb_keyboard_player_reserved_slot(CFB_KEYBOARD_PLAYER_2));
    CHECK(cfb_pad_owners_free_slot(&owners)==0);
    const CfbPadDevice devices[3]={device(1,11),device(2,22),device(3,33)};
    CfbPadArrangement plan;
    cfb_pad_owners_arrange(&owners,devices,NULL,1,&plan);
    CHECK(slot_in(&plan,1)==0 && cfb_pad_owners_free_slot(&owners)==1);
    /* The second controller shares Player 2 with the keyboard rather than taking a player the game does not use. */
    cfb_pad_owners_arrange(&owners,devices,NULL,2,&plan);
    CHECK(slot_in(&plan,2)==1);
    cfb_pad_owners_arrange(&owners,devices,NULL,3,&plan);
    CHECK(slot_in(&plan,3)==2);

    CfbPadOwners plain;
    cfb_pad_owners_init(&plain);
    cfb_pad_owners_limit(&plain,CFB_LOCAL_PLAYERS);
    cfb_pad_owners_reserve(&plain,cfb_keyboard_player_reserved_slot(CFB_KEYBOARD_PLAYER_1));
    cfb_pad_owners_reserve(&plain,-1);
    cfb_pad_owners_arrange(&plain,devices,NULL,2,&plan);
    CHECK(slot_in(&plan,1)==0 && slot_in(&plan,2)==1);
    cfb_pad_owners_reserve(&plain,7);
    CHECK(plain.reserved==-1);
}

static void requested_players(void) {
    CfbPadOwners owners;
    cfb_pad_owners_init(&owners);
    cfb_pad_owners_limit(&owners,CFB_LOCAL_PLAYERS);
    const CfbPadDevice devices[3]={device(1,11),device(2,22),device(3,33)};
    CfbPadArrangement plan;

    /* Player 2 for the first controller, Disabled for the second: the third takes Player 1. */
    int requests[3]={2,CFB_PAD_REQUEST_DISABLED,CFB_PAD_REQUEST_AUTO};
    cfb_pad_owners_arrange(&owners,devices,requests,3,&plan);
    CHECK(slot_in(&plan,1)==1 && slot_in(&plan,2)==-1 && slot_in(&plan,3)==0);
    CHECK(plan.assigned[0].reason==CFB_PAD_ASSIGN_REQUESTED || plan.assigned[1].reason==CFB_PAD_ASSIGN_REQUESTED);

    /* Two ask for Player 1: the first detected gets it, the other plays as Auto and the line says why. */
    cfb_pad_owners_init(&owners);
    cfb_pad_owners_limit(&owners,CFB_LOCAL_PLAYERS);
    int both[2]={1,1};
    cfb_pad_owners_arrange(&owners,devices,both,2,&plan);
    CHECK(slot_in(&plan,1)==0 && slot_in(&plan,2)==1);
    for (size_t i=0;i<plan.assigned_count;++i)
        if (plan.assigned[i].device.instance==2) CHECK(plan.assigned[i].requested==1 && plan.assigned[i].conflict_slot==0);

    /* A later request moves an Auto controller that holds the player, and says so. */
    cfb_pad_owners_init(&owners);
    cfb_pad_owners_limit(&owners,CFB_LOCAL_PLAYERS);
    cfb_pad_owners_arrange(&owners,devices,NULL,1,&plan);
    CHECK(slot_in(&plan,1)==0);
    int late[2]={CFB_PAD_REQUEST_AUTO,1};
    cfb_pad_owners_arrange(&owners,devices,late,2,&plan);
    CHECK(slot_in(&plan,2)==0 && slot_in(&plan,1)==1 && plan.released_count==1 && plan.released[0]==0);

    /* Nothing is placed twice and a full table leaves the rest unplaced. */
    cfb_pad_owners_init(&owners);
    const CfbPadDevice many[6]={device(1,1),device(2,2),device(3,3),device(4,4),device(5,5),device(6,6)};
    cfb_pad_owners_arrange(&owners,many,NULL,6,&plan);
    CHECK(plan.assigned_count==4 && plan.unplaced_count==2);
    cfb_pad_owners_arrange(&owners,many,NULL,6,&plan);
    CHECK(plan.assigned_count==0);
}

static void telemetry(void) {
    CfbPadTelemetry *t=cfb_pad_telemetry_new();
    CHECK(t!=NULL);
    if (!t) return;
    char line[CFB_PAD_TELEMETRY_LINE];
    int due=0;
    for (int i=0;i<1000;++i) due+=cfb_pad_telemetry_note(t,CFB_PAD_EVENT_ASSIGNMENT,1,line,sizeof(line));
    CHECK(due==4);
    CHECK(cfb_pad_telemetry_note(t,CFB_PAD_EVENT_ASSIGNMENT,9,line,sizeof(line))==0);
    CHECK(cfb_pad_telemetry_note(t,CFB_PAD_EVENT_SWAP,2,line,sizeof(line))==1 && strstr(line,"local_controller_swap_detected") &&
          strstr(line,"player=2"));
    CfbPadAssignment moved={1,device(3,3),CFB_PAD_ASSIGN_MOVED,0,-1,1,0,-1,0};
    char lines[CFB_PAD_EVENT_COUNT][CFB_PAD_TELEMETRY_LINE];
    CHECK(cfb_pad_telemetry_lines(t,&moved,lines)==2 && strstr(lines[0],"assignment") && strstr(lines[1],"reassignment"));
    for (size_t i=0;i<2;++i) CHECK(!strstr(lines[i],"serial") && !strstr(lines[i],"\\\\") && !strstr(lines[i],"/dev/"));
    cfb_pad_telemetry_free(t);
}

int main(void) {
    face_swap();
    keyboard_player();
    saved_list();
    identical_models();
    auto_players();
    reserved_keyboard_slot();
    requested_players();
    telemetry();
    printf("%s (%d checks, %d failures)\n",failures ? "pad logic tests FAILED" : "pad logic tests OK",checks,failures);
    return failures ? 1 : 0;
}
