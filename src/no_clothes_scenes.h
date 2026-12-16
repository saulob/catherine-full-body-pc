/* No Clothes F9 scene list: the stages and cinematics that show the three women, and the queued scene transition
 * the game thread runs for the selected entry. */
#ifndef CFB_NO_CLOTHES_SCENES_H
#define CFB_NO_CLOTHES_SCENES_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    int scene;
    uint32_t length;
    uint8_t params[48];
    int delay;
    uint32_t pre_global;
} CfbNoClothesSceneRequest;

size_t cfb_no_clothes_scene_count(void);
const char *cfb_no_clothes_scene_section(size_t index);
const char *cfb_no_clothes_scene_label(size_t index);
int cfb_no_clothes_scene_request(size_t index);
/* Consumed by the title menu loop so the title scene fiber returns before its task is destroyed. */
int cfb_no_clothes_scene_menu_take(void);

/* The task scheduler hook: installs on the supported build when No Clothes is on and Online Play is off. */
int cfb_no_clothes_scenes_install(uint8_t *image, uint64_t size, const char *build, int online);
int cfb_no_clothes_scenes_installed(void);
int cfb_no_clothes_scenes_enabled(void);
void cfb_no_clothes_scenes_set_enabled(int enabled);
void cfb_no_clothes_scenes_reset(void);

/* For tests: the scene request a selection produces and the pending state the game thread consumes. */
int cfb_no_clothes_scene_build(size_t index, CfbNoClothesSceneRequest *out);
int cfb_no_clothes_scenes_pending(void);
int cfb_no_clothes_scenes_take_pending(CfbNoClothesSceneRequest *out);

#ifdef __cplusplus
}
#endif

#endif
