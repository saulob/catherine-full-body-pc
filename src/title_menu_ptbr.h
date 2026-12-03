/* In-memory Portuguese (Brazil) translation of the 39 embedded title-menu descriptions in eboot.bin. */
#ifndef CFB_TITLE_MENU_PTBR_H
#define CFB_TITLE_MENU_PTBR_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Verifies the English title BMD at the supported build's site and writes all 39 pt-BR descriptions in place.
 * Returns the number of entries patched (39), or 0 without modifying memory when verification fails. */
int cfb_title_menu_ptbr_apply(uint8_t *image, uint64_t size, const char *build, char *error, size_t error_size);

#ifdef __cplusplus
}
#endif

#endif
