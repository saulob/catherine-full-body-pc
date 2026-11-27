// Where the launcher window opens and at which size, from the displays and the saved placement, and its log lines.
#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "cfb_displays.h"
#include "placement.h"

namespace cfb {

inline constexpr size_t kMostDisplayLines = 8;
inline constexpr int kLoggedDisplayChanges = 8;

inline Rect RectOf(const SDL_Rect& rect) {
    return {rect.x, rect.y, rect.x + rect.w, rect.y + rect.h};
}

inline std::vector<Rect> UsableAreas(const std::vector<Display>& displays) {
    std::vector<Rect> areas;
    for (const Display& display : displays) {
        areas.push_back(RectOf(display.usable));
    }
    return areas;
}

// The display whose bounds hold the rectangle's centre, else the one it overlaps most; the primary when none.
inline size_t DisplayHolding(const std::vector<Display>& displays, const Rect& rect) {
    const int cx = rect.left + rect.width() / 2, cy = rect.top + rect.height() / 2;
    size_t best = 0;
    int64_t best_area = 0;
    for (size_t i = 0; i < displays.size(); ++i) {
        const Rect bounds = RectOf(displays[i].bounds);
        if (cx >= bounds.left && cx < bounds.right && cy >= bounds.top && cy < bounds.bottom) {
            return i;
        }
        const int64_t width = std::min(rect.right, bounds.right) - std::max(rect.left, bounds.left);
        const int64_t height = std::min(rect.bottom, bounds.bottom) - std::max(rect.top, bounds.top);
        if (width > 0 && height > 0 && width * height > best_area) {
            best_area = width * height;
            best = i;
        }
    }
    return best;
}

// The rectangle is the client area: SDL places the title bar just above its top edge.
inline constexpr int kMinTitleBarVisible = 8;

// Whether some display shows enough of the title bar and the window under it to drag it.
inline bool TitleBarReachable(const Rect& rect, std::span<const Rect> work_areas) {
    for (const Rect& area : work_areas) {
        const int overlap = std::min(rect.right, area.right) - std::max(rect.left, area.left);
        if (overlap >= kMinVisibleWidth && rect.top >= area.top + kMinTitleBarVisible &&
            rect.top <= area.bottom - kMinVisibleHeight) {
            return true;
        }
    }
    return false;
}

// Moves the rectangle, keeping its size, the least needed to bring its whole title bar onto the display's usable area.
inline Rect WithReachableTitleBar(const Rect& rect, const Display& display) {
    const Rect area = RectOf(display.usable);
    const int title_bar = static_cast<int>(kWindowDecorationHeight * display.scale + 0.5f);
    const int left = std::clamp(rect.left, area.left - rect.width() + kMinVisibleWidth, area.right - kMinVisibleWidth);
    const int top = std::clamp(rect.top, area.top + title_bar, std::max(area.top + title_bar, area.bottom - kMinVisibleHeight));
    return {left, top, left + rect.width(), top + rect.height()};
}

struct LauncherWindowPlan {
    size_t display = 0;  // index in the displays list, primary first
    Rect rect;           // requested position and size in desktop pixels
    int min_width = 0;
    int min_height = 0;
    PlacementSource source = PlacementSource::kNone;
    bool moved = false;  // a restored rectangle moved so its title bar can be reached
};

// A restored rectangle is used as saved, on the display that holds it, unless its title bar could not be reached. Otherwise the logical size is scaled for the
// primary display, fitted to its usable area and centred there the way SDL centres a window. `displays` is not empty.
inline LauncherWindowPlan PlanLauncherWindow(const std::vector<Display>& displays, const OpenPlacement& open, int width,
                                             int height, int min_width, int min_height) {
    LauncherWindowPlan plan;
    plan.source = open.source;
    if (open.source == PlacementSource::kSaved) {
        plan.rect = open.restore->normal;
        plan.display = DisplayHolding(displays, plan.rect);
        if (!TitleBarReachable(plan.rect, UsableAreas(displays))) {
            plan.rect = WithReachableTitleBar(plan.rect, displays[plan.display]);
            plan.moved = true;
        }
    } else {
        const Display& primary = displays.front();
        int w = 0, h = 0;
        ScaledWindowSize(width, height, primary, w, h);
        const SDL_Rect& area = w <= primary.usable.w && h <= primary.usable.h ? primary.usable : primary.bounds;
        const int x = area.x + (area.w - w) / 2, y = area.y + (area.h - h) / 2;
        plan.rect = {x, y, x + w, y + h};
    }
    const float scale = displays[plan.display].scale;
    plan.min_width = ScaledMinimum(min_width, scale, plan.rect.width());
    plan.min_height = ScaledMinimum(min_height, scale, plan.rect.height());
    return plan;
}

struct MinimumSize {
    int width = 0;
    int height = 0;
    bool operator==(const MinimumSize&) const = default;
};

// The minimum a window moved to `display` gets: what it would have been opened with there.
inline MinimumSize MinimumSizeOn(const Display& display, int width, int height, int min_width, int min_height) {
    int w = 0, h = 0;
    ScaledWindowSize(width, height, display, w, h);
    return {ScaledMinimum(min_width, display.scale, w), ScaledMinimum(min_height, display.scale, h)};
}

// SDL's view of the window: logical size, its pixels and scales, and the window flags.
struct WindowMetrics {
    int x = 0, y = 0;
    int width = 0, height = 0;
    int pixel_width = 0, pixel_height = 0;
    float display_scale = 0.0f;
    float pixel_density = 0.0f;
    uint64_t flags = 0;
    bool hidden = false;
    bool minimized = false;
    bool maximized = false;
    bool fullscreen = false;
};

inline std::string WindowMetricsLine(std::string_view stage, const WindowMetrics& m) {
    char line[320];
    std::snprintf(line, sizeof(line),
                  "Launcher window: stage=%.*s x=%d y=%d width=%d height=%d pixel_width=%d pixel_height=%d "
                  "display_scale=%.2f pixel_density=%.2f hidden=%d minimized=%d maximized=%d fullscreen=%d flags=0x%llx",
                  int(stage.size()), stage.data(), m.x, m.y, m.width, m.height, m.pixel_width, m.pixel_height,
                  m.display_scale, m.pixel_density, m.hidden ? 1 : 0, m.minimized ? 1 : 0, m.maximized ? 1 : 0,
                  m.fullscreen ? 1 : 0, static_cast<unsigned long long>(m.flags));
    return line;
}

} // namespace cfb
