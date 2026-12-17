// gl_renderer.h — SingleScreen textured-quad presentation.
#pragma once

#include <string>

#include "moon/core.h"
#include "moon/geometry.h"

namespace moon {

class GlRenderer {
public:
    GlRenderer() = default;
    ~GlRenderer();
    GlRenderer(const GlRenderer&) = delete;
    GlRenderer& operator=(const GlRenderer&) = delete;

    bool init(std::string* error);
    void shutdown();
    bool upload(Screen screen, const Frame& frame);
    void draw(Screen screen, const ViewportRect& viewport, bool linear_filter,
              Size window);

private:
    unsigned int program_ = 0;
    unsigned int vao_ = 0;
    unsigned int vbo_ = 0;
    unsigned int top_texture_ = 0;
    unsigned int bottom_texture_ = 0;
    uint64_t top_sequence_ = 0;
    uint64_t bottom_sequence_ = 0;
    int window_size_loc_ = -1;
};

}  // namespace moon
