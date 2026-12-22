#ifndef CFB_NO_CLOTHES_MOVIE_H
#define CFB_NO_CLOTHES_MOVIE_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Configures the prepared game folder (data/Model.cpk supplies c20_00.GFS, c03_03.gfs and c20_00_35020.GAP). */
void cfb_no_clothes_movie_configure(const char *app0);
/* Runtime file open observer and Videodec2 NV12 frame observer for No Clothes. Renders Rin's nude 3D model from the
 * game's own archives over data/movie2/mov332.usm (event e350/020) when No Clothes is active. */
void cfb_no_clothes_movie_opened(const char *guest, const char *host);
void cfb_no_clothes_movie_frame(const void *decoder, uint8_t *luma, uint8_t *chroma, uint32_t pitch, uint32_t width,
                                uint32_t height, int64_t pts);
int cfb_no_clothes_movie_is_target(const char *guest);
void cfb_no_clothes_movie_reset(void);

#ifdef __cplusplus
}
#endif

#endif
