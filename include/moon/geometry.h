// geometry.h — SingleScreen viewport math.
//
// moon-factory always presents exactly one 256x192 DS screen. The viewport
// modes are intentionally presentation-only: the guest never learns that the
// image was rotated or scaled.
#pragma once

#include <string>

namespace moon {

struct Size {
    int w = 0;
    int h = 0;
};

enum class ViewportMode {
    Original = 0,   // native orientation, integer scale, centred
    Landscape = 1,  // native orientation, largest aspect-correct fit
    Portrait = 2,   // rotate the image 90 degrees clockwise, fit
};

const char* viewport_mode_name(ViewportMode mode);
bool parse_viewport_mode(const std::string& text, ViewportMode* out);

struct ViewportRect {
    float x = 0.0f;
    float y = 0.0f;
    float w = 0.0f;
    float h = 0.0f;
    bool rotated = false;   // content rotated 90 degrees clockwise
    double scale = 0.0;
};

// Compute the destination rectangle in window pixels. `integer_scale` forces
// an integer scale where one is available (Original always does). The result
// is centred and never larger than the window.
ViewportRect compute_viewport(Size window, Size content, ViewportMode mode,
                              bool integer_scale);

struct PointF {
    float x = 0.0f;
    float y = 0.0f;
};

// Map a window-space point into content pixel space. Returns false when the
// point is outside the viewport. Coordinates are clamped to the content.
bool map_window_to_content(PointF window_point, const ViewportRect& viewport,
                           Size content, PointF* out);

// UV coordinates for the four quadrants of the destination rectangle, in
// draw order top-left, top-right, bottom-right, bottom-left. A rotated
// viewport swaps U/V so a single textured quad performs the rotation.
struct QuadUV {
    float tl[2];
    float tr[2];
    float br[2];
    float bl[2];
};
QuadUV viewport_quad_uv(const ViewportRect& viewport);

}  // namespace moon
