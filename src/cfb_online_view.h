#ifndef CFB_ONLINE_VIEW_H
#define CFB_ONLINE_VIEW_H

#include <stdint.h>

#define CFB_ONLINE_VIEW_ROWS 202
#define CFB_ONLINE_VIEW_TEXT 128

typedef enum {
    CFB_PROMPT_NO_BUTTON,
    CFB_PROMPT_XBOX_Y,
    CFB_PROMPT_PS_TRIANGLE,
} CfbPromptButton;

typedef struct {
    char prompt[CFB_ONLINE_VIEW_TEXT]; /* beside the game's own Confirm and Return: "Invite Friend", "SauloB invited" */
    CfbPromptButton prompt_button;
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

typedef struct {
    const uint8_t *rgba;
    int width, height;
    const uint8_t *font;
    int font_size;
} CfbHudPromptArtwork;

#ifdef __cplusplus
extern "C" {
#endif
/* Game thread, each pad sample of the local player: the buttons the game may see. */
uint32_t runtime_online_menu_buttons(uint32_t buttons);
/* The overlay holds the game's input while a page is open. */
int runtime_online_menu_captures(void);
/* Any thread: 1 when there is anything to draw. */
int runtime_online_menu_view(CfbOnlineView *view);
/* Artwork loaded before the video core starts and borrowed for the game session. */
const CfbHudPromptArtwork *cfb_hud_prompt_artwork(void);
#ifdef __cplusplus
}
#endif

#endif
