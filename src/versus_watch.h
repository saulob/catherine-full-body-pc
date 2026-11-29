#ifndef CFB_VERSUS_WATCH_H
#define CFB_VERSUS_WATCH_H
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* A versus round as the game holds it: the puzzle stage (manager +0x668), the result controller its PZL_COMPE_* scripts
   read ([[[stage +0xf8] +0x10] +0x6a28]), and the fields those scripts publish and consume. The controller's state and
   panel timers are diagnostics only: it is allocated during stage preparation and is not a round signal. */
typedef int (*CfbVersusRead)(uint64_t address, void *out, size_t size, void *context);
typedef int (*CfbVersusWrite)(uint64_t address, const void *data, size_t size, void *context);

typedef struct {
    int stage;                /* a puzzle stage is loaded */
    uint64_t stage_address;   /* the stage object, 0 while none */
    uint32_t stage_id, floor;
    uint32_t result_bits;     /* stage +0x48: PZL_COMPE_RESULT_END_SYNC's result latches */
    uint64_t controller;      /* owner +0x6a28, 0 while none */
    int32_t state;            /* its +0x1c; -1 without a controller */
    uint8_t panels;           /* +0x94/+0x3b58/+0x5918 panel timers still running */
    uint8_t gameover_sync;    /* owner +0x2df0 bit 0x10: PZL_GAMEOVER_SYNC ran */
    uint8_t gameover_done;    /* owner +0x118 timer finished, as PZL_GAMEOVER reads it */
    uint8_t players;          /* player characters found in the manager */
    uint8_t my_player;        /* PZL_PLAYER_NUM: 0 or 1 */
    uint8_t win[2];           /* player +0x5f0, as PZL_GET_WIN reads it */
    uint8_t playing;          /* a player action or its counter is live */
} CfbVersusSample;

/* `manager` is the absolute address of the puzzle manager pointer; `player_table` the game's two-entry player object
   table and `player_vtable` the player class (0 accepts any object). */
void cfb_versus_watch_start(uint64_t manager, uint64_t player_table, uint64_t player_vtable, CfbVersusRead read,
                            CfbVersusWrite write, void *context);
void cfb_versus_watch_stop(void);
/* 0 when not started. */
int cfb_versus_sample(CfbVersusSample *out);
/* Publishes the two result latches PZL_COMPE_RESULT_END_SYNC writes, for a result both peers verified. Other bits are
   kept. 0 when not started, no stage, the address is not writable, or the latches are already set. */
int cfb_versus_publish_result(uint32_t bits);

#ifdef __cplusplus
}
#endif
#endif
