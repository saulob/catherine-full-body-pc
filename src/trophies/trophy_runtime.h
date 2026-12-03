#ifndef CFB_TROPHY_RUNTIME_H
#define CFB_TROPHY_RUNTIME_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* portuguese: trophy names and details in Brazilian Portuguese (the pt-BR text language). */
void trophy_runtime_configure(const char *app0, const char *user_dir, int portuguese);

/* Grades as the notice sink receives them. */
enum { TROPHY_NOTICE_UNKNOWN = 0, TROPHY_NOTICE_BRONZE, TROPHY_NOTICE_SILVER, TROPHY_NOTICE_GOLD, TROPHY_NOTICE_PLATINUM };
/* Called on the unlocking thread for each trophy a successful unlock earns (a platinum follows the trophy that
 * completed the set): name is empty when the trophy list cannot be read, icon_path empty when there is none. The sink
 * must return at once. */
typedef void (*TrophyNoticeSink)(int id, int grade, const char *name_utf8, const char *icon_path_utf8);
void trophy_runtime_set_notice_sink(TrophyNoticeSink sink);

int32_t trophy_runtime_create_context(int32_t *context, int32_t user, uint32_t label, uint64_t options);
int32_t trophy_runtime_create_handle(int32_t *handle);
int32_t trophy_runtime_register_context(int32_t context, int32_t handle, uint64_t options);
int32_t trophy_runtime_destroy_handle(int32_t handle);
int32_t trophy_runtime_destroy_context(int32_t context);
int32_t trophy_runtime_unlock(int32_t context, int32_t handle, int32_t trophy_id, int32_t *platinum_id);
int32_t trophy_runtime_game_info(int32_t context, int32_t handle, void *details, void *data);
int32_t trophy_runtime_trophy_info(int32_t context, int32_t handle, int32_t trophy_id, void *details, void *data);
int32_t trophy_runtime_unlock_state(int32_t context, int32_t handle, uint32_t *flags, uint32_t *count);

#ifdef __cplusplus
}
#endif

#endif
