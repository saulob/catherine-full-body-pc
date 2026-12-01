/* What the runtime UI draws of the in-game Online overlay (runtime_online_menu.cpp fills it, the video core draws it):
 * plain text only, never an address, a room or a key. */
#ifndef CFB_ONLINE_VIEW_H
#define CFB_ONLINE_VIEW_H

#include <stdint.h>

#define CFB_ONLINE_VIEW_ROWS 202
#define CFB_ONLINE_VIEW_TEXT 128

typedef struct {
    char prompt[CFB_ONLINE_VIEW_TEXT]; /* beside the game's own Confirm and Return: "Invite Friend", "SauloB invited" */
    char prompt_button[16];            /* "Y"/"Triangle" when the prompt is the shortcut, else empty */
    int dialog_open;
    int invitation;
    char dialog_title[CFB_ONLINE_VIEW_TEXT];
    int row_count;
    char rows[CFB_ONLINE_VIEW_ROWS][CFB_ONLINE_VIEW_TEXT];
    uint8_t row_selectable[CFB_ONLINE_VIEW_ROWS];
    int cursor;
    char confirm[16], back[16]; /* "A"/"Cross", "B"/"Circle" */
    char note[CFB_ONLINE_VIEW_TEXT];
} CfbOnlineView;

#ifdef __cplusplus
extern "C" {
#endif
/* Game thread, each pad sample of the local player: the buttons the game may see. */
uint32_t runtime_online_menu_buttons(uint32_t buttons);
/* The overlay holds the game's input while a page is open. */
int runtime_online_menu_captures(void);
/* Any thread: 1 when there is anything to draw. */
int runtime_online_menu_view(CfbOnlineView *view);
#ifdef __cplusplus
}
#endif

#endif
