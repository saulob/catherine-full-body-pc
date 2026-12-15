/* Local controller ownership: which connected gamepad drives player N (pad handle N). A connected gamepad keeps its
 * player until it disconnects; a returning gamepad takes its old player back when that player is free; any other
 * gamepad takes the lowest free player, leaving a reserved player (Keyboard Player 2) to the keyboard until no other
 * player the game uses is free. A gamepad with a requested player (Controller Assignment) takes that player, moving an
 * Auto gamepad that held it; one with Disabled takes none. */
#ifndef CFB_PAD_OWNER_H
#define CFB_PAD_OWNER_H

#include <stddef.h>
#include <stdint.h>

#include "cfb_pad_assign.h"

#ifdef __cplusplus
extern "C" {
#endif

#define CFB_PAD_OWNER_SLOTS 4
#define CFB_PAD_OWNER_KNOWN 8

typedef struct {
    uint32_t instance;  /* SDL instance id: unique while connected, new on every reconnect */
    uint64_t identity;  /* the same device across reconnects when the platform tells; 0 = unknown */
    int player_index;   /* SDL player index (the XInput user index), -1 = none */
} CfbPadDevice;

typedef enum {
    CFB_PAD_ASSIGN_NEW,       /* first time this device is seen, or unknown identity */
    CFB_PAD_ASSIGN_RECLAIM,   /* a returning device took its previous player back */
    CFB_PAD_ASSIGN_MOVED,     /* a returning device found its previous player taken */
    CFB_PAD_ASSIGN_REQUESTED, /* the device took the player it was assigned */
} CfbPadAssignReason;

typedef struct {
    int slot;
    CfbPadDevice device;
    CfbPadAssignReason reason;
    int previous_slot;  /* -1 unless reason is MOVED */
    int swapped_with;   /* the slot of the controller that took the other side of a proven exchange, else -1 */
    uint32_t generation;
    int requested;      /* the player assigned to the device (1-4), 0 = Auto */
    int conflict_slot;  /* the player that kept the device from its request, or that it lost to a request; else -1 */
    int displaced;      /* the device lost its player to another device's request */
} CfbPadAssignment;

typedef struct {
    struct {
        int used;
        CfbPadDevice device;
        int previous_slot;
        int request;
    } active[CFB_PAD_OWNER_SLOTS];
    struct {
        uint64_t identity;
        int slot;
        uint32_t seen;
    } known[CFB_PAD_OWNER_KNOWN];
    uint32_t generation;
    int reserved; /* -1: none */
    int players;  /* the players the game uses; the slots past them take a gamepad only when these are all in use */
} CfbPadOwners;

void cfb_pad_owners_init(CfbPadOwners *owners);
int cfb_pad_owners_slot_of(const CfbPadOwners *owners, uint32_t instance);
int cfb_pad_owners_free_slot(const CfbPadOwners *owners);
/* Keeps `slot` (-1: none) for a non-gamepad owner: a gamepad takes it only when every other player is in use. */
void cfb_pad_owners_reserve(CfbPadOwners *owners, int slot);
/* The first `players` slots (1 to CFB_PAD_OWNER_SLOTS) are the ones a reserved slot competes with. */
void cfb_pad_owners_limit(CfbPadOwners *owners, int players);
void cfb_pad_owners_release(CfbPadOwners *owners, int slot);
/* Gives the devices of one scan that have no player yet a free player; returns how many assignments it wrote. */
size_t cfb_pad_owners_assign(CfbPadOwners *owners, const CfbPadDevice *devices, size_t count, CfbPadAssignment *out,
                             size_t capacity);

#define CFB_PAD_OWNER_CANDIDATES 16

typedef struct {
    CfbPadAssignment assigned[CFB_PAD_OWNER_CANDIDATES];
    size_t assigned_count;
    int released[CFB_PAD_OWNER_SLOTS]; /* players whose gamepad moved for a request: the caller closes them */
    size_t released_count;
    uint32_t unplaced[CFB_PAD_OWNER_CANDIDATES]; /* instances that found no free player */
    size_t unplaced_count;
} CfbPadArrangement;

/* cfb_pad_owners_assign with the player each device asked for (parallel to `devices`; NULL: all Auto). A request is
 * 1-4, CFB_PAD_REQUEST_AUTO (0) or CFB_PAD_REQUEST_DISABLED (-1: the device is left out). Two devices asking for one
 * player: the one that holds it, else the first in scan order, gets it; the other plays as Auto. */
void cfb_pad_owners_arrange(CfbPadOwners *owners, const CfbPadDevice *devices, const int *requests, size_t count,
                            CfbPadArrangement *out);

typedef enum {
    CFB_PAD_EVENT_ASSIGNMENT,   /* local_controller_assignment */
    CFB_PAD_EVENT_REASSIGNMENT, /* local_controller_reassignment */
    CFB_PAD_EVENT_SWAP,         /* local_controller_swap_detected */
    CFB_PAD_EVENT_COUNT
} CfbPadEvent;

typedef struct CfbPadTelemetry CfbPadTelemetry;

CfbPadTelemetry *cfb_pad_telemetry_new(void);
void cfb_pad_telemetry_free(CfbPadTelemetry *telemetry);
/* Counts the event for a player (1-4). Returns whether a log line is due (per event and player: the first, then every
 * tenth power) and writes it to `line`. */
int cfb_pad_telemetry_note(CfbPadTelemetry *telemetry, CfbPadEvent event, int player, char *line, size_t size);
#define CFB_PAD_TELEMETRY_LINE 112
/* Counts the assignment's events; writes the due lines (at most CFB_PAD_EVENT_COUNT) and returns how many. */
size_t cfb_pad_telemetry_lines(CfbPadTelemetry *telemetry, const CfbPadAssignment *assignment,
                               char (*lines)[CFB_PAD_TELEMETRY_LINE]);

#ifdef __cplusplus
}
#endif

#endif
