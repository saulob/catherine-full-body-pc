#ifndef CFB_MOVIE_OVERLAY_PTBR_H
#define CFB_MOVIE_OVERLAY_PTBR_H

/* pt-BR replacements for the English burned into a few movies' pictures (Babel HUD and tutorials, the phone, a question
 * card, signs, the opening and closing credits' headings). Each decoded picture of a covered movie, verified by the size
 * and CRC32 of the player's own file, has the English inside table rectangles erased from neighbouring pixels (or a flat
 * panel) and the Portuguese drawn with font/Catherine.ttf from Base.cpk. Moving text follows tracks: per-frame corner
 * keyframes (measured offline) that place the text box in perspective. Nothing but numbers and text ships; no pixels. */

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Turns the overlay on; `app0` is the prepared game folder (data/Base.cpk holds the font). Returns the movies covered. */
int cfb_movie_overlay_ptbr_configure(const char *app0);
/* Runtime file system observer: the guest opened `guest` (host file `host`). */
void cfb_movie_overlay_ptbr_opened(const char *guest, const char *host);
/* Videodec2 frame observer (cfb_video_observer.h). */
void cfb_movie_overlay_ptbr_frame(const void *decoder, uint8_t *luma, uint8_t *chroma, uint32_t pitch, uint32_t width,
                                  uint32_t height, int64_t pts);

#ifdef __cplusplus
}

#include <cstddef>
#include <filesystem>
#include <memory>
#include <string_view>
#include <vector>

namespace cfb::movie_overlay {

struct Rect {
    int x = 0, y = 0, w = 0, h = 0;
};

struct Picture {
    uint8_t* luma = nullptr;
    uint8_t* chroma = nullptr; // interleaved U, V at half resolution
    uint32_t pitch = 0, width = 0, height = 0;
};

struct MovieInfo {
    const char* name; // "movie2/mov316.usm"
    uint64_t size;
    uint32_t head_crc; // CRC32 of the first min(size, 1 MiB) bytes
    uint16_t width, height;
    size_t item_count;
};

struct ItemReport {
    size_t item = 0;
    Rect rect;          // clipped to the picture
    int english = 0;    // pixels keyed as English text
    int erased = 0;     // pixels replaced
    int alpha = 0;      // 0..256 Portuguese text opacity
};

size_t MovieCount();
const MovieInfo& Movie(size_t index);
int MovieOf(std::string_view guest_path); // -1 when not covered
std::string_view ItemText(size_t movie, size_t item);
Rect ItemRect(size_t movie, size_t item, uint32_t frame); // unclipped; w 0 when the item is not shown at `frame`
// Tracked items: the corners of the item's text box in the picture at `frame` (x, y of the top-left, top-right,
// bottom-right, bottom-left); false for an untracked or hidden item.
bool ItemQuad(size_t movie, size_t item, uint32_t frame, float quad[8]);
bool ItemKeyed(size_t movie, size_t item, uint8_t luma, uint8_t u, uint8_t v); // looks like the English
bool ItemSteady(size_t movie, size_t item);
uint32_t HeadCrc(const std::filesystem::path& file, uint64_t* size); // 0 and size 0 when unreadable
bool Verify(size_t movie, const std::filesystem::path& file);
bool LoadFont(const std::filesystem::path& app0); // font/Catherine.ttf from data/Base.cpk, once
bool FontReady();
void PrepareText(size_t movie); // renders the movie's Portuguese once (done when its file opens)

class Painter {
public:
    explicit Painter(size_t movie);
    ~Painter();
    Painter(const Painter&) = delete;
    Painter& operator=(const Painter&) = delete;
    // Paints display frame `frame`; the pictures' pixels change only inside the reported rectangles.
    void Paint(uint32_t frame, const Picture& picture, std::vector<ItemReport>* report = nullptr);

private:
    struct State;
    std::unique_ptr<State> state_;
};

} // namespace cfb::movie_overlay
#endif

#endif
