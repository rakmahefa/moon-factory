// test_geometry.cpp — SingleScreen viewport math.
#include <cmath>
#include <cstdio>
#include <string>

#include "moon/geometry.h"

namespace {

int failures = 0;

void check(bool condition, const char* what) {
    if (!condition) {
        std::fprintf(stderr, "FAIL: %s\n", what);
        ++failures;
    }
}

bool near(float a, float b, float epsilon = 0.001f) {
    return std::fabs(a - b) <= epsilon;
}

}  // namespace

int main() {
    using namespace moon;

    check(std::string(viewport_mode_name(ViewportMode::Original)) == "original",
          "original name");
    check(std::string(viewport_mode_name(ViewportMode::Landscape)) ==
              "landscape",
          "landscape name");
    check(std::string(viewport_mode_name(ViewportMode::Portrait)) == "portrait",
          "portrait name");

    ViewportMode mode = ViewportMode::Original;
    check(parse_viewport_mode("Portrait", &mode) && mode == ViewportMode::Portrait,
          "parse portrait is case-insensitive");
    check(!parse_viewport_mode("sideways", &mode), "reject unknown mode");

    const Size content{256, 192};

    // Original: always integer, centred.
    {
        const ViewportRect rect = compute_viewport(
            Size{1000, 760}, content, ViewportMode::Original, false);
        check(near(rect.scale, 3.0), "original scale floors to 3");
        check(near(rect.w, 768.0f) && near(rect.h, 576.0f),
              "original size 768x576");
        check(near(rect.x, 116.0f) && near(rect.y, 92.0f),
              "original centred");
        check(!rect.rotated, "original not rotated");
    }

    // Landscape: aspect fit, fractional when integer scaling is off.
    {
        const ViewportRect rect = compute_viewport(
            Size{1000, 760}, content, ViewportMode::Landscape, false);
        check(std::fabs(rect.scale - 3.90625) < 1e-6,
              "landscape fractional scale");
        check(near(rect.w, 1000.0f), "landscape fills width");
        check(near(rect.h, 750.0f), "landscape keeps aspect");
        check(near(rect.y, 5.0f), "landscape centred vertically");
    }

    // Landscape with integer scaling snaps down to 3x.
    {
        const ViewportRect rect = compute_viewport(
            Size{1000, 760}, content, ViewportMode::Landscape, true);
        check(near(rect.scale, 3.0), "landscape integer scale");
        check(near(rect.w, 768.0f) && near(rect.h, 576.0f),
              "landscape integer fit");
    }

    // Portrait: content rotated 90 degrees clockwise.
    {
        const ViewportRect rect = compute_viewport(
            Size{600, 800}, content, ViewportMode::Portrait, true);
        check(rect.rotated, "portrait rotated");
        check(near(rect.scale, 3.0), "portrait integer scale");
        check(near(rect.w, 576.0f) && near(rect.h, 768.0f),
              "portrait swaps content axes");
        check(near(rect.x, 12.0f) && near(rect.y, 16.0f),
              "portrait centred");
        const QuadUV uv = viewport_quad_uv(rect);
        check(near(uv.tl[0], 0.0f) && near(uv.tl[1], 1.0f),
              "rotated UV top-left samples original bottom-left");
        check(near(uv.br[0], 1.0f) && near(uv.br[1], 0.0f),
              "rotated UV bottom-right samples original top-right");
    }

    // Mapping and clamping.
    {
        const ViewportRect rect = compute_viewport(
            Size{800, 600}, content, ViewportMode::Original, true);
        PointF out;
        check(map_window_to_content(PointF{400.0f, 300.0f}, rect, content, &out),
              "centre maps");
        check(near(out.x, 127.0f) || near(out.x, 128.0f),
              "centre x inside content");
        check(near(out.y, 95.0f) || near(out.y, 96.0f),
              "centre y inside content");

        check(!map_window_to_content(PointF{0.0f, 0.0f}, rect, content, &out),
              "outside viewport rejected");

        check(map_window_to_content(PointF{rect.x, rect.y}, rect, content, &out),
              "top-left maps");
        check(near(out.x, 0.0f) && near(out.y, 0.0f),
              "top-left is content origin");
        check(map_window_to_content(
                  PointF{rect.x + rect.w, rect.y + rect.h}, rect, content, &out),
              "bottom-right edge maps");
        check(near(out.x, 255.0f) && near(out.y, 191.0f),
              "edge clamps to last pixel");
    }

    // Rotated mapping: destination top-left samples original bottom-left;
    // destination top-right samples original top-left.
    {
        const ViewportRect rect = compute_viewport(
            Size{600, 800}, content, ViewportMode::Portrait, true);
        PointF out;
        check(map_window_to_content(PointF{rect.x, rect.y}, rect, content, &out),
              "rotated top-left maps");
        check(near(out.x, 0.0f) && near(out.y, 191.0f),
              "rotated top-left = original bottom-left");
        check(map_window_to_content(
                  PointF{rect.x + rect.w, rect.y}, rect, content, &out),
              "rotated top-right maps");
        check(near(out.x, 0.0f) && near(out.y, 0.0f),
              "rotated top-right = original top-left");
    }

    // Degenerate windows never produce negative dimensions.
    {
        const ViewportRect rect = compute_viewport(
            Size{0, 0}, content, ViewportMode::Original, true);
        check(rect.w == 0.0f && rect.h == 0.0f, "empty window is empty");
        const ViewportRect tiny = compute_viewport(
            Size{64, 48}, content, ViewportMode::Portrait, true);
        check(tiny.w > 0.0f && tiny.h > 0.0f, "tiny window still draws");
    }

    if (failures == 0) {
        std::printf("geometry: all checks passed\n");
        return 0;
    }
    return 1;
}
