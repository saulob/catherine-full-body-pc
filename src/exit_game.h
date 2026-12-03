/* Exit Game: the main menu's sixth row. The game's five-row table is copied past the end of the executable's memory with
 * a sixth row whose handler is this port's, the table's loads and row counts follow, and the description message of the
 * sixth row (the game's unused Upload / Download one) becomes the Exit Game text. The label is launcher/exit_game_art.h.
 * Every site is checked against the bytes it replaces; an executable that differs keeps its five rows. */
#ifndef CFB_EXIT_GAME_H
#define CFB_EXIT_GAME_H

#include <stddef.h>
#include <stdint.h>

#include "game_patch.h"

#ifdef __cplusplus
extern "C" {
#endif

#define CFB_EXIT_GAME_ROWS 5
#define CFB_EXIT_GAME_ROW_BYTES 40
#define CFB_EXIT_GAME_LANGUAGES 5
#define CFB_EXIT_GAME_TABLE_BYTES 256

typedef struct {
    const char *build;         /* CfbGameBuild key */
    uint32_t table;            /* the main menu's five rows */
    uint32_t table_loads[3];   /* lea r13, [rip + table] */
    uint32_t count_loads[6];   /* mov ecx, 5: the row count of the menu routines */
    uint32_t place;            /* colours each row's label, selected or not (count and table) */
    uint32_t select;           /* moves the cursor and reports the confirmed row (count and table) */
    uint32_t dispatch;         /* calls the confirmed row's handler */
    uint32_t new_table;        /* zero bytes past the executable's memory, in the page the data segment ends in */
    uint32_t new_table_end;    /* the end of that page */
    uint32_t messages[CFB_EXIT_GAME_LANGUAGES];    /* the menu messages: English, French, Italian, German, Spanish */
    uint32_t message_crc[CFB_EXIT_GAME_LANGUAGES]; /* of the sixth row's text and its end mark, as the game made it */
} CfbExitGameSites;

const CfbExitGameSites *cfb_exit_game_sites(const char *build);

/* The patterns cfb_exit_game_plan expects once each, for build diagnostics. */
const CfbLocator *cfb_exit_game_locators(size_t *count);

typedef struct {
    CfbPatchSet patches; /* code and message changes, written after the relocations */
    uint64_t table;      /* where the six-row table goes */
    uint64_t table_bytes;
} CfbExitGamePlan;

/* The changes; 0 with a message when the menu is not the verified one (`out` is then empty). Reads only. */
int cfb_exit_game_plan(const uint8_t *image, uint64_t size, const CfbExitGameSites *sites, CfbExitGamePlan *out,
                       char *error, size_t error_size);

/* 1 when no 8-byte relocation write shares a byte with the plan's changes or its table. */
int cfb_exit_game_check_relocations(const CfbExitGamePlan *plan, const uint64_t *targets, size_t count, char *error,
                                    size_t error_size);

/* Builds the six-row table from the relocated first five rows and the host handler. After the relocations and before
 * the plan's changes are written; nothing in the game uses it until they are. 0 when the relocated rows are not the
 * verified ones. */
int cfb_exit_game_write_table(uint8_t *image, uint64_t size, const CfbExitGameSites *sites, uint64_t handler);

/* The menu routines' table and row count: the game's five rows, or the six rows when the plan was written. */
int cfb_exit_game_main_menu(const CfbExitGameSites *sites, uint64_t table, int count);
void cfb_exit_game_set_active(int active);
int cfb_exit_game_active(void);

/* Selects Portuguese (Brazil) for the English title menu Exit Game description slot. */
void cfb_exit_game_set_pt_br(int active);

/* The host's close request: nonzero when it took this one. */
typedef int (*CfbExitGameClose)(void);
void cfb_exit_game_set_host(CfbExitGameClose close);

/* The sixth row's handler (a menu row handler: the title object, returns 0 to stay in the menu). */
CFB_GUEST_ABI int cfb_exit_game_title_entry(void *title);

/* Asks the host to close the game once; later requests do nothing. */
int cfb_exit_game_request(void);
int cfb_exit_game_requested(void);
/* For tests. */
void cfb_exit_game_reset(void);

#ifdef __cplusplus
}
#endif

#endif
