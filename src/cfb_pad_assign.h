/* Which player each controller model plays (Controller Assignment): the saved list, the key that names a model and the
 * rule for identical controllers. The player table that applies it is cfb_pad_owner.h. */
#ifndef CFB_PAD_ASSIGN_H
#define CFB_PAD_ASSIGN_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define CFB_PAD_ASSIGN_MAX 16
#define CFB_PAD_REQUEST_AUTO 0
#define CFB_PAD_REQUEST_DISABLED (-1)
/* 1 to 4 is that player: the game uses the first two, the other slots exist for the runtime's own order. */

extern const char cfb_pad_assign_key[]; /* "controller_assignments" in cfb.ini */

typedef struct {
    uint64_t key; /* cfb_pad_assign_key_from_guid */
    int request;  /* never AUTO: Auto controllers are not stored */
} CfbPadRequest;

typedef struct {
    CfbPadRequest entries[CFB_PAD_ASSIGN_MAX];
    size_t count;
} CfbPadRequests;

/* The same for every controller of one model and driver, and across restarts and reconnects. Never 0. */
uint64_t cfb_pad_assign_key_from_guid(const uint8_t *guid, size_t size);

int cfb_pad_request_from_name(const char *name); /* "auto", "player1".."player4", "disabled"; -2 when it is none */
const char *cfb_pad_request_name(int request);
const char *cfb_pad_request_label(int request);

/* "<16 hex digits>:<name>" entries joined by commas. Entries that are not usable are skipped; returns whether none was. */
int cfb_pad_assign_parse(const char *value, CfbPadRequests *out);
size_t cfb_pad_assign_format(const CfbPadRequests *requests, char *text, size_t size);
void cfb_pad_assign_key_text(uint64_t key, char text[17]);

int cfb_pad_assign_lookup(const CfbPadRequests *requests, uint64_t key);
/* Auto removes the entry. False when the list is full. */
int cfb_pad_assign_set(CfbPadRequests *requests, uint64_t key, int request);

/* The request each present controller plays by. Identical controllers (one key) cannot be told apart: Disabled applies to
 * all of them, a player to the first one only, and the others stay Auto. */
void cfb_pad_assign_resolve(const CfbPadRequests *requests, const uint64_t *keys, size_t count, int *resolved);

/* The saved list of the cfb.ini at `path`; empty without one. */
void cfb_pad_assign_load(const char *path, CfbPadRequests *out);

#ifdef __cplusplus
}
#endif

#endif
