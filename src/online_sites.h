/* The game routines and data the online hooks replace, call or read, each checked against the bytes of the executable
 * family before anything is written. */
#ifndef CFB_ONLINE_SITES_H
#define CFB_ONLINE_SITES_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* A range that differs makes unusable only the groups it belongs to. */
typedef enum {
    CFB_ONLINE_FRIEND_ROOM = 1, /* puzzleSettingTask and its friend room state */
    CFB_ONLINE_SCREENS = 2,     /* every other screen, menu and battle routine */
    CFB_ONLINE_RANKED = 4       /* the Ranked result call and the profile it updates */
} CfbOnlineGroup;

typedef struct {
    const char *build; /* CfbGameBuild key */
    uint32_t title_select, matching, scene, puzzle, battle, options, options_save, ranking, puzzle_setting;
    uint32_t task_exists, versus_active, local_slot, ranking_close;
    uint32_t save_dialog_task, autosave_task;
    uint32_t mode_tables[3], online_table;
    uint32_t result_call, profile_update, local_slot_value, profile_pointer, game_pointer;
} CfbOnlineSites;

const CfbOnlineSites *cfb_online_sites(const char *build);

/* 1 when every site of the CfbOnlineGroup bits `groups` holds its verified bytes; 0 with a message otherwise. The image
 * may be relocated. */
int cfb_online_check(const uint8_t *image, uint64_t size, const CfbOnlineSites *sites, unsigned groups, char *error,
                     size_t error_size);

/* The verified ranges, for tests and overlap checks: 0 past the last one. `group` holds every group of the range. */
int cfb_online_range(size_t index, unsigned *group, uint64_t *offset, const uint8_t **bytes, size_t *length);

#ifdef __cplusplus
}
#endif

#endif
