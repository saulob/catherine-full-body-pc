#ifndef CFB_VIDEO_OBSERVER_H
#define CFB_VIDEO_OBSERVER_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Called on the decoding thread with each NV12 picture the Videodec2 HLE hands the game, before the game reads it (luma
 * pitch * aligned height bytes, then the interleaved chroma); luma is NULL when the decoder is reset or deleted. */
typedef void (*CfbVideoFrameObserver)(const void *decoder, uint8_t *luma, uint8_t *chroma, uint32_t pitch,
                                      uint32_t width, uint32_t height, int64_t pts);
void cfb_videodec_set_frame_observer(CfbVideoFrameObserver observer);

#ifdef __cplusplus
}
#endif

#endif
