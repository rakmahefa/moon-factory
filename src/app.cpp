#include "app.h"

#include <SDL3/SDL.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <sstream>

#include <imgui.h>
#include <backends/imgui_impl_opengl3.h>
#include <backends/imgui_impl_sdl3.h>

#include "moon/geometry.h"
#include "util/process.h"

namespace moon {
namespace {

const char* const kRomSha1 = "121b5dfdde869e828f9dfbb2f139e970bf25a8b8";

std::string utc_clock() {
    const auto now = std::chrono::system_clock::now();
    const std::time_t t = std::chrono::system_clock::to_time_t(now);
    std::tm tm{};
#if defined(_WIN32)
    localtime_s(&tm, &t);
#else
    localtime_r(&t, &tm);
#endif
    char buffer[16];
    std::strftime(buffer, sizeof(buffer), "%H:%M:%S", &tm);
    return buffer;
}

uint32_t parse_address(const char* text) {
    if (!text) return 0;
    char* end = nullptr;
    const unsigned long value = std::strtoul(text, &end, 0);
    if (end == text) return 0;
    return static_cast<uint32_t>(value);
}

}  // namespace

App::App() = default;

App::~App() { shutdown(); }

bool App::init(SDL_Window* window, const AppOptions& options,
               std::string* error) {
    window_ = window;
    options_ = options;
    integer_scale_ = options.integer_scale;
    linear_filter_ = options.linear_filter;
    show_ui_ = options.show_ui;
    viewport_mode_ = options.viewport_mode;
    auto_heal_ = options.auto_heal;
    auto_hook_ = options.auto_hook;
    heal_threshold_ = std::max(1, options.heal_threshold);

    gl_ = SDL_GL_CreateContext(window_);
    if (!gl_) {
        if (error) *error = std::string("SDL_GL_CreateContext failed: ") +
                            SDL_GetError();
        return false;
    }
    if (!SDL_GL_MakeCurrent(window_, gl_)) {
        if (error) *error = std::string("SDL_GL_MakeCurrent failed: ") +
                            SDL_GetError();
        return false;
    }
    SDL_GL_SetSwapInterval(1);

    if (!renderer_.init(error)) return false;

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
    ImGui::StyleColorsDark();
    ImGuiStyle& style = ImGui::GetStyle();
    style.WindowRounding = 8.0f;
    style.ChildRounding = 6.0f;
    style.FrameRounding = 5.0f;
    style.PopupRounding = 6.0f;
    style.ScrollbarRounding = 6.0f;
    style.GrabRounding = 5.0f;
    style.WindowBorderSize = 1.0f;
    style.FrameBorderSize = 0.0f;
    style.Colors[ImGuiCol_WindowBg] = ImVec4(0.055f, 0.05f, 0.09f, 0.94f);
    style.Colors[ImGuiCol_Header] = ImVec4(0.25f, 0.2f, 0.5f, 0.65f);
    style.Colors[ImGuiCol_HeaderHovered] = ImVec4(0.35f, 0.28f, 0.65f, 0.8f);
    style.Colors[ImGuiCol_Button] = ImVec4(0.22f, 0.18f, 0.42f, 0.9f);
    style.Colors[ImGuiCol_ButtonHovered] = ImVec4(0.35f, 0.28f, 0.62f, 1.0f);
    style.Colors[ImGuiCol_FrameBg] = ImVec4(0.12f, 0.1f, 0.2f, 0.9f);
    style.Colors[ImGuiCol_TitleBgActive] = ImVec4(0.15f, 0.12f, 0.28f, 1.0f);

    ImGui_ImplSDL3_InitForOpenGL(window_, gl_);
    ImGui_ImplOpenGL3_Init("#version 330");

    heal_ = std::make_unique<HealRecorder>(options_.repo_root,
                                            "records/heal/functions.jsonl");
    heal_->load(nullptr);
    hooks_ = std::make_unique<HookRegistry>(options_.repo_root,
                                             "records/hooks/catalog.jsonl");
    hooks_->load(nullptr);

    core_kind_edit_ = options_.core.kind == CoreKind::Mock ? 0 : 1;
    std::snprintf(host_edit_, sizeof(host_edit_), "%s", options_.core.host.c_str());
    port_edit_ = options_.core.port;
    drive_frames_ = options_.core.drive_frames;
    std::snprintf(dispatch_log_edit_, sizeof(dispatch_log_edit_), "%s",
                  options_.core.dispatch_log.c_str());

    core_ = options_.core.kind == CoreKind::Mock ? make_mock_core()
                                                 : make_tcp_core();
    std::string core_error;
    if (!core_->start(options_.core, &core_error)) {
        if (error) *error = core_error;
        return false;
    }
    log("moon-factory " MOON_FACTORY_VERSION " started with " +
        std::string(core_->name()) + " core");
    log("ROM: " + (options_.rom_path.empty() ? std::string("(none selected)")
                                            : options_.rom_path));
    log(std::string("expected RF3 USA SHA-1: ") + kRomSha1);
    if (heal_->record_count() > 0) {
        log("loaded " + std::to_string(heal_->record_count()) +
            " heal record(s), " + std::to_string(heal_->pending_count()) +
            " pending");
    }
    if (hooks_->size() > 0) {
        log("loaded " + std::to_string(hooks_->size()) + " hook(s)");
    }

    last_auto_check_ms_ = SDL_GetTicks();
    last_status_ms_ = SDL_GetTicks();
    fps_window_start_ms_ = SDL_GetTicks();
    return true;
}

void App::shutdown() {
    if (core_) {
        core_->stop();
        core_.reset();
    }
    if (ImGui::GetCurrentContext()) {
        ImGui_ImplOpenGL3_Shutdown();
        ImGui_ImplSDL3_Shutdown();
        ImGui::DestroyContext();
    }
    renderer_.shutdown();
    if (gl_) {
        SDL_GL_DestroyContext(gl_);
        gl_ = nullptr;
    }
}

void App::frame() {
    if (!running_) return;
    process_events();
    maybe_auto_heal();
    maybe_auto_hook();

    if (!heal_job_seen_finished_ && heal_job_.finished()) {
        heal_job_seen_finished_ = true;
        heal_log_ += "\n" + heal_job_.output();
        log("heal process finished with exit code " +
            std::to_string(heal_job_.exit_code()));
        if (heal_) {
            std::string err;
            if (!heal_->reload(&err)) log("heal reload failed: " + err);
        }
    }
    if (!hook_job_seen_finished_ && hook_job_.finished()) {
        hook_job_seen_finished_ = true;
        hook_log_ += "\n" + hook_job_.output();
        log("hook codegen finished with exit code " +
            std::to_string(hook_job_.exit_code()));
    }

    if (top_frame_) {
        if (top_frame_->sequence != top_sequence_) {
            renderer_.upload(Screen::Top, *top_frame_);
            top_sequence_ = top_frame_->sequence;
        }
    }
    if (bottom_frame_) {
        if (bottom_frame_->sequence != bottom_sequence_) {
            renderer_.upload(Screen::Bottom, *bottom_frame_);
            bottom_sequence_ = bottom_frame_->sequence;
        }
    }

    update_input();
    render_frame();

    const uint64_t now = SDL_GetTicks();
    ++fps_window_frames_;
    if (now - fps_window_start_ms_ >= 1000) {
        fps_ = static_cast<double>(fps_window_frames_) * 1000.0 /
               static_cast<double>(now - fps_window_start_ms_);
        fps_window_frames_ = 0;
        fps_window_start_ms_ = now;
    }
    if (now - last_status_ms_ > 5000) {
        last_status_ms_ = now;
        if (core_) {
            const CoreStatus status = core_->status();
            log(std::string(core_->name()) + ": " + status.detail +
                " frames=" + std::to_string(status.frames) +
                " vblank=" + std::to_string(status.vblanks) +
                " coverage=" + std::to_string(status.coverage_entries));
        }
    }
}

void App::process_events() {
    if (!core_) return;
    top_frame_ = core_->latest_frame(Screen::Top);
    bottom_frame_ = core_->latest_frame(Screen::Bottom);

    CoreEvents events;
    core_->poll_events(&events);
    int auto_hooks = 0;
    for (const CoverageEntry& entry : events.coverage) {
        if (!heal_) continue;
        const bool added = heal_->record_coverage(entry, "tier3");
        if (added) {
            char buffer[128];
            std::snprintf(buffer, sizeof(buffer),
                          "first hit: %s 0x%08X %s hits=%llu caller=0x%08X",
                          entry.cpu == 7 ? "arm7" : "arm9", entry.pc,
                          entry.thumb ? "thumb" : "arm",
                          static_cast<unsigned long long>(entry.hits),
                          entry.caller);
            log(buffer);
        }
        if (auto_hook_ && hooks_ && auto_hooks < 8) {
            const std::string mode = entry.thumb ? "thumb" : "arm";
            if (!hooks_->has_address(entry.cpu, entry.pc, mode)) {
                std::string err;
                HookInfo hook = hooks_->record_from_coverage(
                    entry, "auto", &err);
                if (!hook.id.empty()) {
                    ++auto_hooks;
                    log("auto hook: " + hook.category + " / " + hook.name +
                        " (" + hook.description.substr(0, 72) + "...)");
                }
            }
        }
    }
    for (const DispatchMiss& miss : events.dispatch_misses) {
        if (heal_ && heal_->record_dispatch_miss(miss)) {
            log("dispatch miss recorded: " +
                std::string(miss.cpu == 7 ? "arm7" : "arm9") + " 0x" +
                [&] {
                    char buffer[16];
                    std::snprintf(buffer, sizeof(buffer), "%08X", miss.pc);
                    return std::string(buffer);
                }() + (miss.thumb ? " thumb" : " arm"));
        }
    }
    if (auto_heal_ && heal_ && !heal_job_.running() &&
        heal_->pending_count() >= static_cast<size_t>(heal_threshold_)) {
        start_heal();
    }
}

void App::maybe_auto_heal() {
    if (!auto_heal_ || !heal_ || heal_job_.running()) return;
    const uint64_t now = SDL_GetTicks();
    if (now - last_auto_check_ms_ < 10000) return;
    last_auto_check_ms_ = now;
    if (heal_->pending_count() >= static_cast<size_t>(heal_threshold_)) {
        start_heal();
    }
}

void App::maybe_auto_hook() {
    // Automatic hooks are recorded directly as coverage arrives in
    // process_events(); this hook exists for future policies (rate limiting,
    // category filters) and keeps the UI timer honest.
}

void App::update_input() {
    if (!core_) return;
    const bool* keys = SDL_GetKeyboardState(nullptr);
    InputState input;
    if (keys) {
        auto press = [&](SDL_Scancode code, int bit) {
            if (keys[code]) input.keys |= static_cast<uint16_t>(1u << bit);
        };
        press(SDL_SCANCODE_X, 0);          // A
        press(SDL_SCANCODE_Z, 1);          // B
        press(SDL_SCANCODE_BACKSPACE, 2);  // Select
        press(SDL_SCANCODE_RETURN, 3);     // Start
        press(SDL_SCANCODE_RIGHT, 4);
        press(SDL_SCANCODE_LEFT, 5);
        press(SDL_SCANCODE_UP, 6);
        press(SDL_SCANCODE_DOWN, 7);
        press(SDL_SCANCODE_W, 8);          // R
        press(SDL_SCANCODE_Q, 9);          // L
        press(SDL_SCANCODE_S, 10);         // X
        press(SDL_SCANCODE_A, 11);         // Y
    }

    if (screen_bottom_ && !ImGui::GetIO().WantCaptureMouse) {
        float mx = 0.0f;
        float my = 0.0f;
        const SDL_MouseButtonFlags buttons = SDL_GetMouseState(&mx, &my);
        if (buttons & SDL_BUTTON_MASK(SDL_BUTTON_LEFT)) {
            // SDL mouse coordinates are window points; the viewport math is
            // in physical pixels (HiDPI displays scale the two differently).
            int logical_w = 0;
            int logical_h = 0;
            int pixel_w = 0;
            int pixel_h = 0;
            SDL_GetWindowSize(window_, &logical_w, &logical_h);
            SDL_GetWindowSizeInPixels(window_, &pixel_w, &pixel_h);
            if (logical_w > 0 && logical_h > 0) {
                mx *= static_cast<float>(pixel_w) /
                      static_cast<float>(logical_w);
                my *= static_cast<float>(pixel_h) /
                      static_cast<float>(logical_h);
            }
            const ViewportRect viewport = current_viewport();
            PointF mapped;
            if (map_window_to_content(PointF{mx, my}, viewport,
                                      Size{kScreenW, kScreenH}, &mapped)) {
                input.touch_down = true;
                input.touch_x = static_cast<int>(mapped.x);
                input.touch_y = static_cast<int>(mapped.y);
            }
        }
    }
    input_ = input;
    core_->set_input(input_);
}

void App::render_frame() {
    int w = 0;
    int h = 0;
    SDL_GetWindowSizeInPixels(window_, &w, &h);
    if (w <= 0 || h <= 0) return;
    const Screen screen = screen_bottom_ ? Screen::Bottom : Screen::Top;
    const ViewportRect viewport = current_viewport();
    renderer_.draw(screen, viewport, linear_filter_, Size{w, h});

    ImGui_ImplOpenGL3_NewFrame();
    ImGui_ImplSDL3_NewFrame();
    ImGui::NewFrame();
    if (show_ui_) draw_dashboard();
    ImGui::Render();
    ImGui_ImplOpenGL3_RenderDrawData(ImGui::GetDrawData());
    SDL_GL_SwapWindow(window_);
}

void App::handle_event(const SDL_Event& event) {
    ImGui_ImplSDL3_ProcessEvent(&event);
    if (event.type == SDL_EVENT_QUIT) {
        running_ = false;
        return;
    }
    if (event.type != SDL_EVENT_KEY_DOWN || event.key.repeat) return;
    if (ImGui::GetIO().WantCaptureKeyboard) return;
    switch (event.key.scancode) {
        case SDL_SCANCODE_F1:
            show_ui_ = !show_ui_;
            break;
        case SDL_SCANCODE_F2:
            viewport_mode_ = static_cast<ViewportMode>(
                (static_cast<int>(viewport_mode_) + 1) % 3);
            log(std::string("viewport: ") + viewport_mode_name(viewport_mode_));
            break;
        case SDL_SCANCODE_F5:
            screen_bottom_ = false;
            break;
        case SDL_SCANCODE_F6:
            screen_bottom_ = true;
            break;
        case SDL_SCANCODE_F7:
            integer_scale_ = !integer_scale_;
            break;
        case SDL_SCANCODE_F8:
            linear_filter_ = !linear_filter_;
            break;
        case SDL_SCANCODE_ESCAPE:
            if (!show_ui_) running_ = false;
            break;
        default:
            break;
    }
}

void App::start_heal() {
    if (!heal_ || heal_job_.running()) return;
    const std::string script =
        (std::filesystem::path(options_.repo_root) / "tools/heal.py").string();
    std::string command = shell_quote(options_.python) + " " +
                          shell_quote(script) + " --repo " +
                          shell_quote(options_.repo_root) + " --apply";
    if (!options_.recompiler.empty()) {
        command += " --recompiler " + shell_quote(options_.recompiler);
    }
    command += " --json";
    heal_log_ += "\n> " + command + "\n";
    heal_job_seen_finished_ = false;
    if (!heal_job_.start(command, options_.repo_root)) {
        heal_job_seen_finished_ = true;
        heal_log_ += "failed to start heal process\n";
        log("failed to start heal process");
        return;
    }
    last_auto_check_ms_ = SDL_GetTicks();
    log("healing " + std::to_string(heal_->pending_count()) +
        " pending first-hit record(s)");
}

void App::start_hook_codegen() {
    if (hook_job_.running()) return;
    const std::string script =
        (std::filesystem::path(options_.repo_root) / "tools/hooks.py").string();
    const std::string out =
        (std::filesystem::path(options_.repo_root) / "generated/hooks").string();
    const std::string command =
        shell_quote(options_.python) + " " + shell_quote(script) + " --repo " +
        shell_quote(options_.repo_root) + " --out-dir " + shell_quote(out);
    hook_log_ += "\n> " + command + "\n";
    hook_job_seen_finished_ = false;
    if (!hook_job_.start(command, options_.repo_root)) {
        hook_job_seen_finished_ = true;
        hook_log_ += "failed to start hook codegen\n";
        log("failed to start hook codegen");
        return;
    }
    log("regenerating hook catalog");
}

void App::apply_core_config() {
    CoreConfig config = options_.core;
    config.kind = core_kind_edit_ == 0 ? CoreKind::Mock : CoreKind::Tcp;
    config.host = host_edit_;
    config.port = port_edit_;
    config.drive_frames = drive_frames_;
    config.dispatch_log = dispatch_log_edit_;
    if (core_) core_->stop();
    core_ = config.kind == CoreKind::Mock ? make_mock_core() : make_tcp_core();
    std::string error;
    if (!core_->start(config, &error)) {
        log(std::string(core_->name()) + " core start failed: " + error);
        core_ = make_mock_core();
        core_->start(options_.core, nullptr);
        return;
    }
    options_.core = config;
    top_frame_.reset();
    bottom_frame_.reset();
    top_sequence_ = bottom_sequence_ = 0;
    if (config.kind == CoreKind::Mock) {
        log("mock core restarted");
    } else {
        log("TCP core -> " + config.host + ":" + std::to_string(config.port) +
            (config.drive_frames ? " (host clocks frames)" : " (attach mode)"));
    }
}

ViewportRect App::current_viewport() const {
    int w = 0;
    int h = 0;
    SDL_GetWindowSizeInPixels(window_, &w, &h);
    // Keep the single DS screen clear of the developer sidebar.
    const int sidebar = show_ui_ ? 440 : 0;
    const int available_w = std::max(1, w - sidebar);
    ViewportRect viewport = compute_viewport(
        Size{available_w, h}, Size{kScreenW, kScreenH}, viewport_mode_,
        integer_scale_);
    viewport.x += static_cast<float>(sidebar);
    return viewport;
}

void App::log(const std::string& line) {
    session_log_ += "[" + utc_clock() + "] " + line + "\n";
    if (session_log_.size() > 24000) {
        const size_t cut = session_log_.size() - 20000;
        const size_t newline = session_log_.find('\n', cut);
        if (newline != std::string::npos) session_log_.erase(0, newline + 1);
        else session_log_.erase(0, cut);
    }
}

std::string App::status_line() const {
    if (!core_) return "no core";
    const CoreStatus status = core_->status();
    std::ostringstream out;
    out << core_->name() << " · "
        << (status.connected ? "connected" : "offline") << " · "
        << status.detail << " · " << status.frames << " frames";
    return out.str();
}

void App::refresh_hook_form() {
    if (!hooks_) return;
    const uint32_t address = parse_address(hook_address_);
    if (!address) {
        hook_preview_ = {};
        return;
    }
    hook_preview_ = hooks_->suggest(hook_cpu_, address, hook_thumb_);
    if (hook_name_[0] == '\0') {
        std::snprintf(hook_name_, sizeof(hook_name_), "%s",
                      hook_preview_.name.c_str());
    }
    if (hook_category_[0] == '\0') {
        std::snprintf(hook_category_, sizeof(hook_category_), "%s",
                      hook_preview_.category.c_str());
    }
    if (hook_description_[0] == '\0') {
        std::snprintf(hook_description_, sizeof(hook_description_), "%s",
                      hook_preview_.description.c_str());
    }
}

void App::add_hook_from_form() {
    if (!hooks_) return;
    HookInfo hook;
    hook.address = parse_address(hook_address_);
    hook.mode = hook_thumb_ ? "thumb" : "arm";
    hook.name = hook_name_;
    hook.category = hook_category_;
    hook.description = hook_description_;
    hook.note = hook_note_;
    hook.source = "manual";
    hook.enabled = true;
    std::string error;
    HookInfo stored = hooks_->record(hook, &error);
    if (stored.id.empty() && !error.empty()) {
        hook_status_ = error;
        log("hook record failed: " + error);
        return;
    }
    hook_status_ = "recorded " + stored.id + " — rebuild to activate";
    log("hook recorded: " + stored.id + " [" + stored.category + "] " +
        stored.name);
}

}  // namespace moon
