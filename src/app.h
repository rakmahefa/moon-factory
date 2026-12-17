// app.h — the moon-factory desktop application.
#pragma once

#include <SDL3/SDL.h>

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "moon/core.h"
#include "moon/geometry.h"
#include "moon/heal.h"
#include "moon/hooks.h"
#include "render/gl_renderer.h"
#include "util/process.h"

namespace moon {

struct AppOptions {
    std::string repo_root;
    std::string rom_path;
    std::string python = "python3";
    std::string recompiler;
    CoreConfig core;
    bool auto_heal = false;
    bool auto_hook = false;
    int heal_threshold = 4;
    bool show_ui = true;
    ViewportMode viewport_mode = ViewportMode::Original;
    bool integer_scale = true;
    bool linear_filter = false;
};

class App {
public:
    App();
    ~App();

    bool init(SDL_Window* window, const AppOptions& options, std::string* error);
    void shutdown();
    void frame();
    bool alive() const { return running_; }

    void handle_event(const SDL_Event& event);

private:
    void tick_core();
    void process_events();
    void update_input();
    void maybe_auto_heal();
    void maybe_auto_hook();
    void render_frame();
    void draw_dashboard();
    void draw_session_panel();
    void draw_heal_panel();
    void draw_hooks_panel();
    void draw_log_panel();
    void draw_about_panel();

    void start_heal();
    void start_hook_codegen();
    void apply_core_config();
    void log(const std::string& line);
    void add_hook_from_form();
    void refresh_hook_form();
    std::string status_line() const;
    ViewportRect current_viewport() const;

    SDL_Window* window_ = nullptr;
    SDL_GLContext gl_ = nullptr;
    AppOptions options_{};
    std::unique_ptr<Core> core_;
    GlRenderer renderer_;
    std::unique_ptr<HealRecorder> heal_;
    std::unique_ptr<HookRegistry> hooks_;

    FramePtr top_frame_;
    FramePtr bottom_frame_;
    uint64_t top_sequence_ = 0;
    uint64_t bottom_sequence_ = 0;
    InputState input_{};

    bool running_ = true;
    bool show_ui_ = true;
    bool show_about_ = false;
    bool screen_bottom_ = false;
    bool integer_scale_ = true;
    bool linear_filter_ = false;
    ViewportMode viewport_mode_ = ViewportMode::Original;

    // Core connection editor (0 = mock, 1 = TCP).
    int core_kind_edit_ = 0;
    char host_edit_[64] = "127.0.0.1";
    int port_edit_ = 19842;
    bool drive_frames_ = false;
    char dispatch_log_edit_[512] = {};

    // Self-improvement controls.
    bool auto_heal_ = false;
    bool auto_hook_ = false;
    int heal_threshold_ = 4;
    uint64_t last_auto_check_ms_ = 0;
    uint64_t last_auto_hook_ms_ = 0;
    ProcessJob heal_job_;
    ProcessJob hook_job_;
    std::string heal_log_;
    std::string hook_log_;
    bool heal_job_seen_finished_ = true;
    bool hook_job_seen_finished_ = true;
    bool heal_reload_pending_ = false;

    // Hook recording form.
    char hook_address_[32] = "0x02000800";
    char hook_name_[96] = {};
    char hook_category_[48] = {};
    char hook_description_[512] = {};
    char hook_note_[256] = {};
    int hook_cpu_ = 9;
    bool hook_thumb_ = false;
    HookInfo hook_preview_{};
    std::string hook_status_;
    std::string selected_category_;
    bool show_pending_only_ = false;

    std::string session_log_;
    uint64_t last_status_ms_ = 0;
    uint64_t fps_window_start_ms_ = 0;
    uint64_t fps_window_frames_ = 0;
    double fps_ = 0.0;
};

}  // namespace moon
