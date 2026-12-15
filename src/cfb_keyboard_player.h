/* Keyboard Player: which game player the keyboard plays, saved in cfb.ini. Player 1 (the default) shares player 1 with
 * the first controller and reserves nothing; Player 2 keeps player 2 for the keyboard while another player the game uses
 * is free; Disabled removes the keyboard from gameplay only. */
#ifndef CFB_KEYBOARD_PLAYER_H
#define CFB_KEYBOARD_PLAYER_H

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    CFB_KEYBOARD_PLAYER_1,
    CFB_KEYBOARD_PLAYER_2,
    CFB_KEYBOARD_PLAYER_DISABLED,
    CFB_KEYBOARD_PLAYER_COUNT
} CfbKeyboardPlayer;

/* The players the game uses at once: the Controls page offers no more. */
#define CFB_LOCAL_PLAYERS 2

extern const char *const cfb_keyboard_player_key;

int cfb_keyboard_player_from_name(const char *name); /* "1", "2", "disabled" (case-insensitive); -1 when unknown */
const char *cfb_keyboard_player_name(int setting);   /* the saved name; "1" for a number that is no setting */
const char *cfb_keyboard_player_label(int setting);  /* "Player 1", "Player 2", "Disabled" */
/* The slot (0-1) the keyboard plays; -1 when Disabled. */
int cfb_keyboard_player_slot(int setting);
/* The slot controllers leave to the keyboard while another is free; -1 for Player 1 and Disabled. */
int cfb_keyboard_player_reserved_slot(int setting);
/* The setting saved in the cfb.ini at `path`; Player 1 for a missing file, line or unusable value. */
int cfb_keyboard_player_load(const char *path);

#ifdef __cplusplus
}
#endif

#endif
