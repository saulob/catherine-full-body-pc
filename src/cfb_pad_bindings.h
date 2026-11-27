/* Controller bindings saved by the launcher: which gamepad button presses each PS4 button. Stored one line per PS4
 * button (pad_cross = b), as SDL's gamepad button names. The runtime turns the lines that differ from the defaults into
 * a CFB_PAD_MAP value and applies it before the environment's own CFB_PAD_MAP, which keeps priority. A bound PS4 button
 * loses its default sources; one gamepad button may press several PS4 buttons. L2 and R2 always follow their triggers
 * too: a button bound to them adds to the trigger. */
#ifndef CFB_PAD_BINDINGS_H
#define CFB_PAD_BINDINGS_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* The PS4 buttons in the order of the runtime's CFB_PAD_MAP names and the launcher's rows. */
typedef enum {
    CFB_PAD_CROSS, CFB_PAD_CIRCLE, CFB_PAD_SQUARE, CFB_PAD_TRIANGLE,
    CFB_PAD_L1, CFB_PAD_R1, CFB_PAD_L2, CFB_PAD_R2, CFB_PAD_L3, CFB_PAD_R3,
    CFB_PAD_OPTIONS, CFB_PAD_TOUCHPAD,
    CFB_PAD_DPAD_UP, CFB_PAD_DPAD_DOWN, CFB_PAD_DPAD_LEFT, CFB_PAD_DPAD_RIGHT,
    CFB_PAD_COUNT
} CfbPadAction;

/* A source is an SDL_GamepadButton; the triggers are axes and only ever the defaults of L2 and R2. */
#define CFB_PAD_SOURCE_NONE (-1)
#define CFB_PAD_SOURCE_LEFT_TRIGGER 0x100
#define CFB_PAD_SOURCE_RIGHT_TRIGGER 0x101

typedef struct {
    const char *ini_key; /* the line in cfb.ini */
    const char *label;   /* the launcher's row */
    const char *name;    /* the PS4 button in CFB_PAD_MAP */
    int default_source;
} CfbPadInfo;

extern const CfbPadInfo cfb_pad_actions[CFB_PAD_COUNT];

typedef struct { int source[CFB_PAD_COUNT]; } CfbPadBindings;

void cfb_pad_bindings_defaults(CfbPadBindings *bindings);

/* A gamepad button the player may bind: any SDL button but Guide, which belongs to the system. */
int cfb_pad_source_bindable(int source);
/* The source a saved name stands for (case-insensitive): a bindable button, a trigger, or CFB_PAD_SOURCE_NONE. */
int cfb_pad_source_from_name(const char *name);
/* SDL's name for a source; empty for none. */
const char *cfb_pad_source_name(int source);
/* Whether `source` may be saved for `action`: a bindable button, or the action's own default trigger. */
int cfb_pad_source_allowed(CfbPadAction action, int source);

/* Applies one saved line; false when the key is not a binding or the value is not allowed for it. */
int cfb_pad_bindings_apply(CfbPadBindings *bindings, const char *ini_key, const char *value);
/* Defaults, then every valid binding in the cfb.ini at `path`; a missing file or line keeps the default. */
void cfb_pad_bindings_load(const char *path, CfbPadBindings *bindings);
/* The bindings that differ from the defaults as a CFB_PAD_MAP value; returns how many entries it holds. */
int cfb_pad_bindings_spec(const CfbPadBindings *bindings, char *out, size_t size);
/* How many PS4 buttons the source presses, its defaults included. */
int cfb_pad_source_users(const CfbPadBindings *bindings, int source);

#ifdef __cplusplus
}
#endif

#endif
