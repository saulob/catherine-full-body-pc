/* The PS4's Jaguar answers RSQRTPS and RCPPS with AMD's estimate tables; Intel processors give other estimates. The
 * game's vector library refines them with Newton steps, so on Intel a unit vector normalizes to 0.99999994 instead of
 * 1.0 and code that truncates it (the puzzle's hang anchor after a pull) lands one cell short. On an Intel host every
 * site is sent to a thunk that keeps the host estimate's instruction and corrects it to Jaguar's result. */
#ifndef CFB_JAGUAR_RECIP_H
#define CFB_JAGUAR_RECIP_H

#include <stddef.h>
#include <stdint.h>

#include "game_patch.h"

#ifdef __cplusplus
extern "C" {
#endif

#define CFB_RECIP_SITE_COUNT 49
#define CFB_RECIP_THUNK_BYTES 8192
#define CFB_RECIP_TABLE_ENTRIES (1u << 21) /* indexed by the source bits >> 11 */

typedef enum { CFB_RECIP_HOST_JAGUAR, CFB_RECIP_HOST_INTEL, CFB_RECIP_HOST_UNKNOWN } CfbRecipHost;

typedef struct {
    uint32_t window;     /* image offset of the instructions the change replaces */
    uint32_t relay;      /* image offset of the padding that relays a window shorter than 14 bytes; 0 for none */
    uint8_t length;      /* window bytes */
    uint8_t site;        /* offset of the VEX RSQRTPS/RCPPS in the window */
    uint8_t site_length;
    uint8_t rsqrt;       /* 1 RSQRTPS, 0 RCPPS */
    uint8_t dst, src;    /* xmm numbers */
    uint8_t bytes[17];   /* the window as the game has it */
} CfbRecipSite;

/* The sites of a CfbGameBuild key; NULL for any other build. */
const CfbRecipSite *cfb_recip_sites(const char *build);

/* What turns the Intel estimate of `bits` into the Jaguar one, by XOR. */
uint32_t cfb_recip_jaguar_xor(int rsqrt, uint32_t bits);

/* The inputs cfb_recip_classify takes the host's estimates of, in this order. */
extern const uint32_t cfb_recip_probe_inputs[4];
/* Which tables a processor uses, from its RSQRTPS and RCPPS results for cfb_recip_probe_inputs. */
CfbRecipHost cfb_recip_classify(const uint32_t rsqrt[4], const uint32_t rcp[4]);
/* The same for this processor; its results go to rsqrt and rcp when they are not NULL. */
CfbRecipHost cfb_recip_host(uint32_t rsqrt[4], uint32_t rcp[4]);

/* Fills the two CFB_RECIP_TABLE_ENTRIES-byte tables the thunks read. */
void cfb_recip_expand(uint8_t *rsqrt_index, uint8_t *rcp_index);

/* Builds the thunks into `thunks` (CFB_RECIP_THUNK_BYTES, executed at thunks_address; the image at image_address,
 * the tables at the given addresses) and the changes that send every site there. Nothing is added unless every site
 * verifies. */
int cfb_recip_plan(const uint8_t *image, uint64_t size, const CfbRecipSite *sites, uint64_t image_address,
                   uint8_t *thunks, uint64_t thunks_address, uint64_t rsqrt_index, uint64_t rcp_index,
                   CfbPatchSet *out, char *error, size_t error_size);

#ifdef __cplusplus
}
#endif

#endif
