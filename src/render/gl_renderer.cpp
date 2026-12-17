#include "render/gl_renderer.h"

#include <cstdio>
#include <string>
#include <vector>

#include "gl_core_3_1.h"

namespace moon {
namespace {

GLuint compile(GLenum type, const char* source, std::string* error) {
    GLuint shader = glCreateShader(type);
    glShaderSource(shader, 1, &source, nullptr);
    glCompileShader(shader);
    GLint ok = GL_FALSE;
    glGetShaderiv(shader, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        GLint length = 0;
        glGetShaderiv(shader, GL_INFO_LOG_LENGTH, &length);
        std::vector<char> log(static_cast<size_t>(length ? length : 1));
        glGetShaderInfoLog(shader, length, nullptr, log.data());
        if (error) *error = "shader compile failed: " + std::string(log.data());
        glDeleteShader(shader);
        return 0;
    }
    return shader;
}

GLuint link(GLuint vertex, GLuint fragment, std::string* error) {
    GLuint program = glCreateProgram();
    glAttachShader(program, vertex);
    glAttachShader(program, fragment);
    glBindAttribLocation(program, 0, "a_pos");
    glBindAttribLocation(program, 1, "a_uv");
    glLinkProgram(program);
    GLint ok = GL_FALSE;
    glGetProgramiv(program, GL_LINK_STATUS, &ok);
    if (!ok) {
        GLint length = 0;
        glGetProgramiv(program, GL_INFO_LOG_LENGTH, &length);
        std::vector<char> log(static_cast<size_t>(length ? length : 1));
        glGetProgramInfoLog(program, length, nullptr, log.data());
        if (error) *error = "program link failed: " + std::string(log.data());
        glDeleteProgram(program);
        return 0;
    }
    return program;
}

constexpr const char* kVertexShader = R"GLSL(
#version 330 core
layout(location = 0) in vec2 a_pos;
layout(location = 1) in vec2 a_uv;
out vec2 v_uv;
void main() {
    v_uv = a_uv;
    gl_Position = vec4(a_pos, 0.0, 1.0);
}
)GLSL";

constexpr const char* kFragmentShader = R"GLSL(
#version 330 core
in vec2 v_uv;
out vec4 o_color;
uniform sampler2D u_tex;
void main() {
    o_color = texture(u_tex, v_uv);
}
)GLSL";

}  // namespace

GlRenderer::~GlRenderer() { shutdown(); }

bool GlRenderer::init(std::string* error) {
    if (ogl_LoadFunctions() != ogl_LOAD_SUCCEEDED) {
        if (error) *error = "OpenGL 3.3 function loading failed";
        return false;
    }
    GLuint vs = compile(GL_VERTEX_SHADER, kVertexShader, error);
    if (!vs) return false;
    GLuint fs = compile(GL_FRAGMENT_SHADER, kFragmentShader, error);
    if (!fs) {
        glDeleteShader(vs);
        return false;
    }
    program_ = link(vs, fs, error);
    glDeleteShader(vs);
    glDeleteShader(fs);
    if (!program_) return false;
    window_size_loc_ = glGetUniformLocation(program_, "u_tex");
    if (window_size_loc_ < 0) window_size_loc_ = 0;

    glGenVertexArrays(1, &vao_);
    glGenBuffers(1, &vbo_);
    glBindVertexArray(vao_);
    glBindBuffer(GL_ARRAY_BUFFER, vbo_);
    glBufferData(GL_ARRAY_BUFFER, sizeof(float) * 6 * 4, nullptr, GL_DYNAMIC_DRAW);
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, sizeof(float) * 4,
                          reinterpret_cast<void*>(0));
    glEnableVertexAttribArray(1);
    glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, sizeof(float) * 4,
                          reinterpret_cast<void*>(sizeof(float) * 2));
    glBindVertexArray(0);

    const auto make_texture = [](unsigned int* out) {
        glGenTextures(1, out);
        glBindTexture(GL_TEXTURE_2D, *out);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, kScreenW, kScreenH, 0,
                     GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
    };
    make_texture(&top_texture_);
    make_texture(&bottom_texture_);
    glBindTexture(GL_TEXTURE_2D, 0);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    return true;
}

void GlRenderer::shutdown() {
    if (top_texture_) glDeleteTextures(1, &top_texture_);
    if (bottom_texture_) glDeleteTextures(1, &bottom_texture_);
    if (vbo_) glDeleteBuffers(1, &vbo_);
    if (vao_) glDeleteVertexArrays(1, &vao_);
    if (program_) glDeleteProgram(program_);
    top_texture_ = bottom_texture_ = vbo_ = vao_ = program_ = 0;
}

bool GlRenderer::upload(Screen screen, const Frame& frame) {
    const unsigned int texture =
        screen == Screen::Top ? top_texture_ : bottom_texture_;
    if (!texture) return false;
    glBindTexture(GL_TEXTURE_2D, texture);
    glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, kScreenW, kScreenH, GL_RGBA,
                    GL_UNSIGNED_BYTE, frame.rgba.data());
    return true;
}

void GlRenderer::draw(Screen screen, const ViewportRect& viewport,
                      bool linear_filter, Size window) {
    glViewport(0, 0, window.w, window.h);
    glClearColor(0.015f, 0.012f, 0.03f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    if (!program_ || viewport.w <= 0.0f || viewport.h <= 0.0f) return;

    const float x0 = (viewport.x / static_cast<float>(window.w)) * 2.0f - 1.0f;
    const float x1 = ((viewport.x + viewport.w) / static_cast<float>(window.w)) * 2.0f - 1.0f;
    const float y0 = 1.0f - (viewport.y / static_cast<float>(window.h)) * 2.0f;
    const float y1 = 1.0f - ((viewport.y + viewport.h) / static_cast<float>(window.h)) * 2.0f;
    const QuadUV uv = viewport_quad_uv(viewport);
    const float vertices[] = {
        x0, y0, uv.tl[0], uv.tl[1],
        x1, y0, uv.tr[0], uv.tr[1],
        x1, y1, uv.br[0], uv.br[1],
        x0, y0, uv.tl[0], uv.tl[1],
        x1, y1, uv.br[0], uv.br[1],
        x0, y1, uv.bl[0], uv.bl[1],
    };
    glBindBuffer(GL_ARRAY_BUFFER, vbo_);
    glBufferSubData(GL_ARRAY_BUFFER, 0, sizeof(vertices), vertices);

    glUseProgram(program_);
    glActiveTexture(GL_TEXTURE0);
    const unsigned int texture =
        screen == Screen::Top ? top_texture_ : bottom_texture_;
    glBindTexture(GL_TEXTURE_2D, texture);
    const GLint filter = linear_filter ? GL_LINEAR : GL_NEAREST;
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, filter);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, filter);
    glUniform1i(window_size_loc_, 0);
    glBindVertexArray(vao_);
    glDrawArrays(GL_TRIANGLES, 0, 6);
    glBindVertexArray(0);
    glUseProgram(0);
}

}  // namespace moon
