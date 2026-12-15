#pragma once
#include <stdio.h>
#ifdef _WIN32
#include <windows.h>
#endif
#ifndef CFB_SDL_COMPAT_POLICY_ONLY
#include <SDL3/SDL.h>
#endif

/* The launcher and the game prepare SDL's gamepad backend the same way, so the controllers the launcher lists are the ones
 * the game opens. HIDAPI stays as SDL chooses it, except under Wine and Proton unless the player set the hint. */
typedef enum { CFB_HIDAPI_LEAVE, CFB_HIDAPI_DISABLE, CFB_HIDAPI_PRESERVE } CfbHidapiAction;

static inline CfbHidapiAction cfb_hidapi_action(int under_wine, const char *configured) {
    if (configured && configured[0]) return CFB_HIDAPI_PRESERVE;
    return under_wine ? CFB_HIDAPI_DISABLE : CFB_HIDAPI_LEAVE;
}

static inline int cfb_running_under_wine(void) {
#ifdef _WIN32
    HMODULE ntdll = GetModuleHandleA("ntdll.dll");
    return ntdll && GetProcAddress(ntdll, "wine_get_version") != NULL;
#else
    return 0;
#endif
}

#ifndef CFB_SDL_COMPAT_POLICY_ONLY
/* Before the first SDL_INIT_GAMEPAD, which reads the hint; later calls see "0" and do nothing. */
static inline void cfb_prepare_sdl_gamepad(void) {
    if (cfb_hidapi_action(cfb_running_under_wine(), SDL_GetHint(SDL_HINT_JOYSTICK_HIDAPI)) != CFB_HIDAPI_DISABLE) return;
    SDL_SetHint(SDL_HINT_JOYSTICK_HIDAPI, "0");
    printf("Runtime: Proton/Wine detected; SDL HIDAPI gamepads disabled for compatibility\n");
}
#endif
