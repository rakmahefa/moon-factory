#include "moon/geometry.h"

#include <algorithm>
#include <cctype>
#include <cmath>

namespace moon {

const char* viewport_mode_name(ViewportMode mode) {
    switch (mode) {
        case ViewportMode::Original: return "original";
        case ViewportMode::Landscape: return "landscape";
        case ViewportMode::Portrait: return "portrait";
    }
    return "original";
}

bool parse_viewport_mode(const std::string& text, ViewportMode* out) {
    std::string lower;
    lower.reserve(text.size());
    for (char c : text) {
        lower.push_back(static_cast<char>(
            std::tolower(static_cast<unsigned char>(c))));
    }
    if (lower == "original") { *out = ViewportMode::Original; return true; }
    if (lower == "landscape") { *out = ViewportMode::Landscape; return true; }
    if (lower == "portrait") { *out = ViewportMode::Portrait; return true; }
    return false;
}

ViewportRect compute_viewport(Size window, Size content, ViewportMode mode,
                              bool integer_scale) {
    ViewportRect out;
    if (window.w <= 0 || window.h <= 0 || content.w <= 0 || content.h <= 0) {
        return out;
    }

    const bool rotated = mode == ViewportMode::Portrait;
    const int cw = rotated ? content.h : content.w;
    const int ch = rotated ? content.w : content.h;

    double scale = std::min(static_cast<double>(window.w) / cw,
                            static_cast<double>(window.h) / ch);
    const bool want_integer = integer_scale || mode == ViewportMode::Original;
    if (want_integer) {
        if (scale >= 1.0) {
            scale = std::floor(scale);
        } else {
            // Tiny windows still get a fractional fit rather than a 0px quad.
            scale = std::max(scale, 0.01);
        }
    }
    scale = std::max(scale, 0.01);

    const float w = static_cast<float>(cw * scale);
    const float h = static_cast<float>(ch * scale);
    out.x = (static_cast<float>(window.w) - w) * 0.5f;
    out.y = (static_cast<float>(window.h) - h) * 0.5f;
    out.w = w;
    out.h = h;
    out.rotated = rotated;
    out.scale = scale;
    return out;
}

bool map_window_to_content(PointF window_point, const ViewportRect& viewport,
                           Size content, PointF* out) {
    if (!out || viewport.w <= 0.0f || viewport.h <= 0.0f) return false;
    const float u = (window_point.x - viewport.x) / viewport.w;
    const float v = (window_point.y - viewport.y) / viewport.h;
    if (u < 0.0f || u > 1.0f || v < 0.0f || v > 1.0f) return false;

    float x;
    float y;
    if (viewport.rotated) {
        // Matches viewport_quad_uv(): destination (u,v) samples original
        // (u'=v, v'=1-u), a 90-degree clockwise content rotation.
        x = v * static_cast<float>(content.w);
        y = (1.0f - u) * static_cast<float>(content.h);
    } else {
        x = u * static_cast<float>(content.w);
        y = v * static_cast<float>(content.h);
    }
    x = std::clamp(x, 0.0f, static_cast<float>(content.w - 1));
    y = std::clamp(y, 0.0f, static_cast<float>(content.h - 1));
    out->x = x;
    out->y = y;
    return true;
}

QuadUV viewport_quad_uv(const ViewportRect& viewport) {
    if (!viewport.rotated) {
        return QuadUV{{0.0f, 0.0f}, {1.0f, 0.0f}, {1.0f, 1.0f}, {0.0f, 1.0f}};
    }
    // 90 degrees clockwise: top-left shows the original bottom-left.
    return QuadUV{{0.0f, 1.0f}, {0.0f, 0.0f}, {1.0f, 0.0f}, {1.0f, 1.0f}};
}

}  // namespace moon
