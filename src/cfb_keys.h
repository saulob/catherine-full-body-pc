/* Keyboard bindings: the actions, their defaults and the saved key names, shared by the launcher, the runtime pad
 * and the video core. Keys are SDL scancodes, saved as the shadPS4 names (space, lshift, f10, pgup...) or SDL's own
 * lowercase names for the rest. */
#ifndef CFB_KEYS_H
#define CFB_KEYS_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    CFB_KEY_LEFT_STICK_UP, CFB_KEY_LEFT_STICK_DOWN, CFB_KEY_LEFT_STICK_LEFT, CFB_KEY_LEFT_STICK_RIGHT,
    CFB_KEY_RIGHT_STICK_UP, CFB_KEY_RIGHT_STICK_DOWN, CFB_KEY_RIGHT_STICK_LEFT, CFB_KEY_RIGHT_STICK_RIGHT,
    CFB_KEY_CROSS, CFB_KEY_CIRCLE, CFB_KEY_SQUARE, CFB_KEY_TRIANGLE,
    CFB_KEY_L1, CFB_KEY_R1, CFB_KEY_L2, CFB_KEY_R2, CFB_KEY_L3, CFB_KEY_R3,
    CFB_KEY_DPAD_UP, CFB_KEY_DPAD_DOWN, CFB_KEY_DPAD_LEFT, CFB_KEY_DPAD_RIGHT,
    CFB_KEY_OPTIONS, CFB_KEY_TOUCHPAD_LEFT, CFB_KEY_TOUCHPAD_RIGHT,
    CFB_KEY_HOTKEY_WINDOW_MODE,
    CFB_KEY_COUNT
} CfbKeyAction;

#define CFB_KEY_FIRST_HOTKEY CFB_KEY_HOTKEY_WINDOW_MODE

typedef struct {
    const char *ini_key; /* the line in cfb.ini */
    const char *label;   /* the launcher's row */
    int default_scancode;
} CfbKeyInfo;

extern const CfbKeyInfo cfb_key_actions[CFB_KEY_COUNT];

typedef struct { int scancode[CFB_KEY_COUNT]; } CfbKeyMap;

void cfb_keys_defaults(CfbKeyMap *map);

/* The scancode a saved name stands for (case-insensitive), or 0 when it names no bindable key. */
int cfb_key_from_name(const char *name);
/* False for no key and for Escape, which cancels a capture. */
int cfb_key_bindable(int scancode);
/* The name saved for a scancode, written to `buffer`; empty when the key is not bindable. */
const char *cfb_key_name(int scancode, char *buffer, size_t size);

/* Applies one saved line to the map; false when the key is not an action or the value names no bindable key. */
int cfb_keys_apply(CfbKeyMap *map, const char *ini_key, const char *value);
/* Defaults, then every valid binding in the cfb.ini at `path`; a missing file or line keeps the default. */
void cfb_keys_load(const char *path, CfbKeyMap *map);

/* Calls `entry` for every "key = value" line of the cfb.ini at `path`, trimmed, comments skipped. */
void cfb_ini_read(const char *path, void (*entry)(const char *key, const char *value, void *context), void *context);

/* Nintendo Controls (src/cfb_pad_face.h): the saved cfb.ini line; 0 for a missing file, line or unusable value, and the
 * vocabulary of the video core's boolean settings. */
extern const char *const cfb_nintendo_controls_key;
int cfb_nintendo_controls_load(const char *path);

#ifdef __cplusplus
}
#endif

#endif
