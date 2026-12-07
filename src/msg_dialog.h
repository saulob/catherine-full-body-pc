/* SceMsgDialog layouts, answers and the dialog log, shared by the runtime and its tests. */
#ifndef CFB_MSG_DIALOG_H
#define CFB_MSG_DIALOG_H

#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "game_patch.h"

#define CFB_MSG_DIALOG_MODE_USER 1
#define CFB_MSG_DIALOG_MODE_PROGRESS 2
#define CFB_MSG_DIALOG_MODE_SYSTEM 3
#define CFB_MSG_DIALOG_PARAM_MODE 56
#define CFB_MSG_DIALOG_PARAM_USER 64
#define CFB_MSG_DIALOG_PARAM_SYSTEM 80

/* SceMsgDialogButtonId; OK is YES and BUTTON1, CANCEL is NO and BUTTON2. */
#define CFB_MSG_DIALOG_BUTTON_NONE 0
#define CFB_MSG_DIALOG_BUTTON_OK 1
#define CFB_MSG_DIALOG_BUTTON_NO 2

/* SceMsgDialogButtonType */
#define CFB_MSG_DIALOG_TYPE_OK 0
#define CFB_MSG_DIALOG_TYPE_YESNO 1
#define CFB_MSG_DIALOG_TYPE_NONE 2
#define CFB_MSG_DIALOG_TYPE_OK_CANCEL 3
#define CFB_MSG_DIALOG_TYPE_WAIT 5
#define CFB_MSG_DIALOG_TYPE_WAIT_CANCEL 6
#define CFB_MSG_DIALOG_TYPE_YESNO_FOCUS_NO 7
#define CFB_MSG_DIALOG_TYPE_OK_CANCEL_FOCUS_CANCEL 8
#define CFB_MSG_DIALOG_TYPE_TWO_BUTTONS 9

#define CFB_MSG_DIALOG_RESULT_BYTES 12

static inline uint32_t cfb_msg_dialog_mode(const unsigned char *param) {
    uint32_t mode;
    memcpy(&mode,param+CFB_MSG_DIALOG_PARAM_MODE,4);
    return mode;
}

/* The button type of a user message; 0 for the other modes. */
static inline uint32_t cfb_msg_dialog_type(const unsigned char *param) {
    const uint32_t mode=cfb_msg_dialog_mode(param);
    const unsigned char *detail=NULL;
    uint32_t type=0;
    if (mode!=CFB_MSG_DIALOG_MODE_USER) return 0;
    memcpy(&detail,param+CFB_MSG_DIALOG_PARAM_USER,sizeof(detail));
    if (detail) memcpy(&type,detail,4);
    return type;
}

static inline int cfb_msg_dialog_asks_confirmation(uint32_t type) {
    return type==CFB_MSG_DIALOG_TYPE_YESNO || type==CFB_MSG_DIALOG_TYPE_OK_CANCEL ||
           type==CFB_MSG_DIALOG_TYPE_YESNO_FOCUS_NO || type==CFB_MSG_DIALOG_TYPE_OK_CANCEL_FOCUS_CANCEL ||
           type==CFB_MSG_DIALOG_TYPE_TWO_BUTTONS;
}

/* Nothing is shown, so no player answers: a confirmation is refused unless the game's own offline start-up flow
 * (`affirm`) is asking whether to go on without the network. Information needs no decision. */
static inline uint32_t cfb_msg_dialog_answer(uint32_t type, int affirm) {
    if (!cfb_msg_dialog_asks_confirmation(type)) return CFB_MSG_DIALOG_BUTTON_OK;
    return affirm ? CFB_MSG_DIALOG_BUTTON_OK : CFB_MSG_DIALOG_BUTTON_NO;
}

/* SceMsgDialogResult: mode, result (0: answered), buttonId. The game reads the button only when the result is 0. */
static inline void cfb_msg_dialog_write_result(unsigned char *out, uint32_t mode, uint32_t button) {
    const uint32_t values[3]={mode,0,button};
    memcpy(out,values,sizeof(values));
}

/* The start-up network check as located in the executable: its state word, the NetworkMessage table object and the
 * state (`ask`) in which the game opens the "continue without the network?" question. */
typedef struct { uint32_t state_rva, table_rva, ask; } CfbMsgDialogFlow;

#define CFB_MSG_DIALOG_CONTINUE_MESSAGE 8
#define CFB_MSG_DIALOG_STATES 15

/* The state machine's entry: stack frame, the state word it dispatches on, the jump table of that dispatch. */
static const short cfb_msg_dialog_machine[]={
    0x55,0x48,0x89,0xE5,0x41,0x57,0x41,0x56,0x53,0x48,0x83,0xE4,0xE0,0x48,0x81,0xEC,CFB_ANY,CFB_ANY,CFB_ANY,CFB_ANY,
    0x4C,0x8B,0x35,CFB_ANY,CFB_ANY,CFB_ANY,CFB_ANY,0x48,0x8D,0x1D,CFB_ANY,CFB_ANY,CFB_ANY,CFB_ANY,
    0x49,0x8B,0x06,0x48,0x89,0x84,0x24,CFB_ANY,CFB_ANY,CFB_ANY,CFB_ANY,0x8B,0x03,0x48,0x83,0xF8,0x0E,
    0x0F,0x87,CFB_ANY,CFB_ANY,CFB_ANY,CFB_ANY,0x48,0x8D,0x0D,CFB_ANY,CFB_ANY,CFB_ANY,CFB_ANY,0x48,0x63,0x04,0x81,0x48,0x01,0xC8,0xFF,0xE0};
#define CFB_MSG_DIALOG_MACHINE_STATE_LEA 27
#define CFB_MSG_DIALOG_MACHINE_JUMP_LEA 57

/* The handler that opens message 8 (YES/NO) and moves the state word on afterwards. */
static const short cfb_msg_dialog_handler[]={
    0x48,0x8D,0x05,CFB_ANY,CFB_ANY,CFB_ANY,CFB_ANY,0xBF,0x08,0x00,0x00,0x00,0xBE,0x01,0x00,0x00,0x00,
    0xC7,0x00,0x00,0x00,0x00,0x00,0xE8,CFB_ANY,CFB_ANY,CFB_ANY,CFB_ANY,0xE8,CFB_ANY,CFB_ANY,CFB_ANY,CFB_ANY,
    0x48,0x8D,0x0D,CFB_ANY,CFB_ANY,CFB_ANY,CFB_ANY,0xC7,0x03,0x0A,0x00,0x00,0x00,0x48,0x89,0x01};
#define CFB_MSG_DIALOG_HANDLER_CALL 23

/* The routine the handler calls to name the message: it looks the text up in a table object by index. */
static const short cfb_msg_dialog_namer[]={
    0x55,0x48,0x89,0xE5,0x53,0x50,0x89,0xF8,0x48,0x8D,0x3D,CFB_ANY,CFB_ANY,CFB_ANY,CFB_ANY,0x89,0xF3,0x89,0xC6,
    0xE8,CFB_ANY,CFB_ANY,CFB_ANY,CFB_ANY,0x48,0x8D,0x0D,CFB_ANY,CFB_ANY,CFB_ANY,CFB_ANY,0x48,0x89,0xC6,0x89,0xDA,
    0x48,0x8B,0x39,0x48,0x8B,0x0F,0x48,0x8B,0x49,0x38,0x48,0x83,0xC4,0x08,0x5B,0x5D,0xFF,0xE1};
#define CFB_MSG_DIALOG_NAMER_TABLE 8

#define CFB_MSG_DIALOG_N(p) (sizeof(p)/sizeof(*(p)))

static inline int cfb_msg_dialog_fail(char *error, size_t size, const char *why) {
    if (error && size) snprintf(error,size,"%s",why);
    return 0;
}

static inline int cfb_msg_dialog_unique(const uint8_t *image, uint64_t size, const short *pattern, size_t count,
                                        uint64_t *at, const char *name, char *error, size_t error_size) {
    char why[96];
    const uint32_t found=cfb_pattern_count(image,size,pattern,count,2,at);
    if (found==1) return 1;
    snprintf(why,sizeof(why),"%s %s",name,found ? "is ambiguous" : "was not found");
    return cfb_msg_dialog_fail(error,error_size,why);
}

/* Finds the network check by its instructions, never by an address: each pattern must occur exactly once, the handler
 * must lie inside the state machine, the jump table must send exactly one state to it, and the call it makes must be
 * the routine that looks a message up in a table. Fails closed: *flow is written only on success. */
static inline int cfb_msg_dialog_locate(const uint8_t *image, uint64_t size, CfbMsgDialogFlow *flow, char *error,
                                        size_t error_size) {
    uint64_t machine=0, handler=0;
    if (!image || !flow) return cfb_msg_dialog_fail(error,error_size,"no executable");
    if (!cfb_msg_dialog_unique(image,size,cfb_msg_dialog_machine,CFB_MSG_DIALOG_N(cfb_msg_dialog_machine),&machine,
                               "network state machine",error,error_size) ||
        !cfb_msg_dialog_unique(image,size,cfb_msg_dialog_handler,CFB_MSG_DIALOG_N(cfb_msg_dialog_handler),&handler,
                               "message 8 handler",error,error_size))
        return 0;
    if (handler<machine || handler-machine>0x1000)
        return cfb_msg_dialog_fail(error,error_size,"message 8 handler is outside the state machine");
    const uint64_t state=cfb_rel32_target(image,size,machine+CFB_MSG_DIALOG_MACHINE_STATE_LEA,7);
    const uint64_t jump=cfb_rel32_target(image,size,machine+CFB_MSG_DIALOG_MACHINE_JUMP_LEA,7);
    const uint64_t namer=cfb_rel32_target(image,size,handler+CFB_MSG_DIALOG_HANDLER_CALL,5);
    if (state==UINT64_MAX || jump==UINT64_MAX || namer==UINT64_MAX || jump+4*CFB_MSG_DIALOG_STATES>size)
        return cfb_msg_dialog_fail(error,error_size,"network check operands fall outside the executable");
    if (!cfb_pattern_at(image,size,namer,cfb_msg_dialog_namer,CFB_MSG_DIALOG_N(cfb_msg_dialog_namer)))
        return cfb_msg_dialog_fail(error,error_size,"message 8 handler does not call the message lookup");
    const uint64_t table=cfb_rel32_target(image,size,namer+CFB_MSG_DIALOG_NAMER_TABLE,7);
    if (table==UINT64_MAX) return cfb_msg_dialog_fail(error,error_size,"message table falls outside the executable");
    unsigned hits=0;
    uint32_t ask=0;
    for (uint32_t i=0;i<CFB_MSG_DIALOG_STATES;++i) {
        int32_t entry;
        memcpy(&entry,image+jump+4*i,4);
        if ((int64_t)jump+entry==(int64_t)handler) { ++hits; ask=i; }
    }
    if (hits!=1) return cfb_msg_dialog_fail(error,error_size,"the state machine does not reach message 8 from exactly one state");
    flow->state_rva=(uint32_t)state;
    flow->table_rva=(uint32_t)table;
    flow->ask=ask;
    return 1;
}

/* The text the game's NetworkMessage table holds for `index`: the table object keeps the message data at +8 and the
 * entry size at +0x14; an entry sits 16 bytes in, its text offset at +4. NULL when the table is not loaded. */
static inline const unsigned char *cfb_msg_dialog_table_text(const unsigned char *table, uint32_t index) {
    const unsigned char *data=NULL;
    int32_t stride, offset;
    memcpy(&data,table+8,sizeof(data));
    memcpy(&stride,table+0x14,4);
    if (!data || stride!=8) return NULL;
    memcpy(&offset,data+0x10+(size_t)index*(size_t)stride+4,4);
    return offset>0 && offset<0x1000000 ? data+offset : NULL;
}

/* True only for the game's own "continue without the network?" question: a YES/NO user message opened while the state
 * machine is in the state that opens it, whose text is the table's message 8 itself (the pointer, not a translation). */
static inline int cfb_msg_dialog_is_continue_prompt(const unsigned char *image_base, const CfbMsgDialogFlow *flow,
                                                    const unsigned char *param) {
    uint32_t state;
    const unsigned char *detail=NULL, *text=NULL;
    if (!image_base || !flow || !param || cfb_msg_dialog_mode(param)!=CFB_MSG_DIALOG_MODE_USER) return 0;
    if (!cfb_msg_dialog_asks_confirmation(cfb_msg_dialog_type(param))) return 0;
    memcpy(&state,image_base+flow->state_rva,4);
    if (state!=flow->ask) return 0;
    memcpy(&detail,param+CFB_MSG_DIALOG_PARAM_USER,sizeof(detail));
    if (!detail) return 0;
    memcpy(&text,detail+8,sizeof(text));
    const unsigned char *expected=cfb_msg_dialog_table_text(image_base+flow->table_rva,CFB_MSG_DIALOG_CONTINUE_MESSAGE);
    return text && text==expected;
}

static inline const char *cfb_msg_dialog_buttons(uint32_t type) {
    switch (type) {
    case CFB_MSG_DIALOG_TYPE_OK: return "OK";
    case CFB_MSG_DIALOG_TYPE_YESNO: return "YES/NO";
    case CFB_MSG_DIALOG_TYPE_NONE: return "none";
    case CFB_MSG_DIALOG_TYPE_OK_CANCEL: return "OK/CANCEL";
    case CFB_MSG_DIALOG_TYPE_WAIT: return "wait";
    case CFB_MSG_DIALOG_TYPE_WAIT_CANCEL: return "wait/CANCEL";
    case CFB_MSG_DIALOG_TYPE_YESNO_FOCUS_NO: return "YES/NO (NO focused)";
    case CFB_MSG_DIALOG_TYPE_OK_CANCEL_FOCUS_CANCEL: return "OK/CANCEL (CANCEL focused)";
    case CFB_MSG_DIALOG_TYPE_TWO_BUTTONS: return "two buttons";
    }
    return "unknown";
}

static inline void cfb_msg_dialog_text(const char *text, char *out, size_t size) {
    size_t n=0;
    for (const char *p=text; p && *p && n+1<size; ++p) out[n++]=*p=='\n' || *p=='\r' ? ' ' : *p;
    out[n]=0;
}

/* One line naming the dialog: its mode, buttons or system message, and text. */
static inline void cfb_msg_dialog_describe(const unsigned char *param, char *out, size_t size) {
    const uint32_t mode=cfb_msg_dialog_mode(param);
    const unsigned char *detail=NULL;
    char text[96]="";
    if (mode>=CFB_MSG_DIALOG_MODE_USER && mode<=CFB_MSG_DIALOG_MODE_SYSTEM)
        memcpy(&detail,param+CFB_MSG_DIALOG_PARAM_USER+8*(mode-1),sizeof(detail));
    uint32_t kind=0;
    if (detail) memcpy(&kind,detail,4);
    if (detail && mode!=CFB_MSG_DIALOG_MODE_SYSTEM) {
        const char *message;
        memcpy(&message,detail+8,sizeof(message));
        cfb_msg_dialog_text(message,text,sizeof(text));
    }
    if (mode==CFB_MSG_DIALOG_MODE_USER)
        snprintf(out,size,"user message, buttons %s, \"%s\"",detail ? cfb_msg_dialog_buttons(kind) : "?",text);
    else if (mode==CFB_MSG_DIALOG_MODE_PROGRESS) snprintf(out,size,"progress bar %u, \"%s\"",kind,text);
    else if (mode==CFB_MSG_DIALOG_MODE_SYSTEM) snprintf(out,size,"system message %u",kind);
    else snprintf(out,size,"mode %u",mode);
}

/* A dialog seen before is not logged again; its count is reported when it reaches 10, 100, 1000... A loop can alternate
 * several dialogs, so the last few distinct ones are remembered. */
#define CFB_DIALOG_REPEAT_SLOTS 8
typedef struct {
    struct { char line[256]; unsigned count; } seen[CFB_DIALOG_REPEAT_SLOTS];
    unsigned next;
} CfbDialogRepeats;

static inline unsigned cfb_dialog_repeat(CfbDialogRepeats *r, const char *line) {
    for (unsigned i=0;i<CFB_DIALOG_REPEAT_SLOTS;++i)
        if (r->seen[i].count && !strcmp(r->seen[i].line,line)) return ++r->seen[i].count;
    const unsigned slot=r->next++%CFB_DIALOG_REPEAT_SLOTS;
    snprintf(r->seen[slot].line,sizeof(r->seen[slot].line),"%s",line);
    r->seen[slot].count=1;
    return 1;
}

static inline int cfb_dialog_count_reported(unsigned count) {
    if (count<10) return count==1;
    while (count%10==0) count/=10;
    return count==1;
}

#endif
