#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>

/* The player's gamepad mapping file, beside the settings file; 0 when it cannot be named. */
static inline int cfb_gamepad_db_path(const char *settings_file, char *out, size_t size) {
    static const char name[]="gamecontrollerdb.txt";
    if (!out || !size) return 0;
    out[0]=0;
    if (!settings_file || !*settings_file) return 0;
    const char *end=strrchr(settings_file,'/'), *back=strrchr(settings_file,'\\');
    if (back && (!end || back>end)) end=back;
    const size_t folder=end ? (size_t)(end-settings_file)+1 : 0;
    if (folder+sizeof(name)>size) return 0;
    memcpy(out,settings_file,folder);
    memcpy(out+folder,name,sizeof(name));
    return 1;
}

/* Joystick GUIDs already reported as having no gamepad mapping in this execution. When it is full a new one stays
 * unreported: dropping an entry would report it again on every scan. */
#define CFB_UNMAPPED_SEEN 32
typedef struct { char guids[CFB_UNMAPPED_SEEN][33]; size_t count; } CfbUnmappedSeen;

static inline int cfb_unmapped_first_sight(CfbUnmappedSeen *seen, const char *guid) {
    if (!seen || !guid) return 0;
    for (size_t i=0;i<seen->count;++i) if (!strncmp(seen->guids[i],guid,sizeof(seen->guids[i])-1)) return 0;
    if (seen->count==CFB_UNMAPPED_SEEN) return 0;
    snprintf(seen->guids[seen->count++],sizeof(seen->guids[0]),"%s",guid);
    return 1;
}

typedef struct {
    const char *name, *guid;
    unsigned vendor, product;
    bool virtual_device, mapping_available;
} CfbJoystickIdentity;

/* Name (when SDL has one), GUID and VID:PID (when SDL knows them); never a serial number, address or path. */
static inline void cfb_unmapped_line(const CfbJoystickIdentity *id, char *line, size_t size) {
    if (!line || !size) return;
    char clean[96]="";
    if (id->name) {
        size_t k=0;
        for (const char *c=id->name;*c && k+1<sizeof(clean);++c) clean[k++]=(unsigned char)*c<0x20 || *c==0x7f ? ' ' : *c;
        clean[k]=0;
    }
    char ids[16]="";
    if (id->vendor || id->product) snprintf(ids,sizeof(ids),", %04x:%04x",id->vendor&0xffffu,id->product&0xffffu);
    snprintf(line,size,"Runtime: joystick without a gamepad mapping: %s%s(guid %s%s%s, gamepad mapping %s); add a line for "
             "this GUID to gamecontrollerdb.txt in the user folder",
             clean,clean[0] ? " " : "",id->guid ? id->guid : "",ids,id->virtual_device ? ", virtual" : "",
             id->mapping_available ? "unusable" : "none");
}
