// main.cpp — window, launcher hand-off and the moon-factory frame loop.
#include <SDL3/SDL.h>
#include <SDL3/SDL_main.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <string>

#include "app.h"

#if defined(MOON_FACTORY_WITH_LAUNCHER)
#include "launcher_profile.h"
#include "recomp_launcher.h"
#endif

namespace {

constexpr const char* kWindowTitle = "moon-factory - Rune Factory 3";
constexpr const char* kRomSha1 =
    "121b5dfdde869e828f9dfbb2f139e970bf25a8b8";

struct CliOptions {
    moon::AppOptions app;
    bool skip_launcher = false;
    bool help = false;
};

void print_usage(const char* argv0) {
    std::printf(
        "moon-factory - Rune Factory 3 static-recompilation harness\n"
        "\n"
        "usage: %s [options]\n"
        "\n"
        "  --repo DIR             project root (default: build-time source dir)\n"
        "  --rom FILE             Nintendo DS ROM (default: rom/rf3-usa.nds)\n"
        "  --mock                 use the built-in demo core (skips launcher)\n"
        "  --tcp                  attach to ndsrecomp's debug server\n"
        "  --host HOST            debug-server host (default 127.0.0.1)\n"
        "  --port PORT            debug-server port (default 19842)\n"
        "  --drive                host clocks guest frames (run_to_event)\n"
        "  --dispatch-log FILE    import ndsrecomp dispatch-miss blocks\n"
        "  --viewport MODE        original | landscape | portrait\n"
        "  --no-integer           allow fractional scaling\n"
        "  --linear               linear texture filtering\n"
        "  --no-ui                hide the developer dashboard\n"
        "  --skip-launcher        boot straight into the harness\n"
        "  --auto-heal            heal automatically at the threshold\n"
        "  --heal-threshold N     pending records before auto-heal (default 4)\n"
        "  --auto-hook            record every new first hit as a hook\n"
        "  --python PATH          Python used by the heal/hook tools\n"
        "  --recompiler PATH      nds_recompile executable for bank rebuilds\n"
        "  --version              print the version and exit\n"
        "  --help                 show this help\n",
        argv0);
}

std::string default_repo_root() {
    namespace fs = std::filesystem;
#if defined(MOON_FACTORY_SOURCE_DIR)
    {
        const fs::path candidate(MOON_FACTORY_SOURCE_DIR);
        if (fs::exists(candidate / "config/rf3/game.toml")) {
            return candidate.string();
        }
    }
#endif
    std::error_code ec;
    fs::path current = fs::current_path(ec);
    if (ec) return ".";
    for (int depth = 0; depth < 8 && !current.empty(); ++depth) {
        if (fs::exists(current / "config/rf3/game.toml", ec)) {
            return current.string();
        }
        if (current == current.parent_path()) break;
        current = current.parent_path();
    }
    return fs::current_path(ec).string();
}

bool file_exists(const std::string& path) {
    if (path.empty()) return false;
    std::error_code ec;
    return std::filesystem::is_regular_file(path, ec);
}

bool parse_int(const char* text, int* out) {
    if (!text || !out) return false;
    char* end = nullptr;
    const long value = std::strtol(text, &end, 10);
    if (end == text || *end != '\0') return false;
    *out = static_cast<int>(value);
    return true;
}

CliOptions parse_cli(int argc, char** argv) {
    CliOptions options;
    options.app.repo_root = default_repo_root();
    options.app.rom_path = options.app.repo_root + "/rom/rf3-usa.nds";

    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        auto next = [&](const char* what) -> const char* {
            if (i + 1 >= argc) {
                std::fprintf(stderr, "moon-factory: %s needs a value\n", what);
                ++i;
                return nullptr;
            }
            return argv[++i];
        };
        if (arg == "--help" || arg == "-h") {
            options.help = true;
        } else if (arg == "--version") {
            std::printf("moon-factory %s\n", MOON_FACTORY_VERSION);
            std::exit(0);
        } else if (arg == "--repo") {
            if (const char* value = next("--repo")) options.app.repo_root = value;
        } else if (arg == "--rom") {
            if (const char* value = next("--rom")) options.app.rom_path = value;
        } else if (arg == "--mock") {
            options.app.core.kind = moon::CoreKind::Mock;
            options.skip_launcher = true;
        } else if (arg == "--tcp") {
            options.app.core.kind = moon::CoreKind::Tcp;
            // Attaching to a running debug server skips the ROM launcher.
            options.skip_launcher = true;
        } else if (arg == "--host") {
            if (const char* value = next("--host")) options.app.core.host = value;
        } else if (arg == "--port") {
            if (const char* value = next("--port")) {
                int port = 0;
                if (parse_int(value, &port)) options.app.core.port = port;
            }
        } else if (arg == "--drive") {
            options.app.core.drive_frames = true;
        } else if (arg == "--dispatch-log") {
            if (const char* value = next("--dispatch-log")) {
                options.app.core.dispatch_log = value;
            }
        } else if (arg == "--viewport") {
            if (const char* value = next("--viewport")) {
                moon::ViewportMode mode = moon::ViewportMode::Original;
                if (moon::parse_viewport_mode(value, &mode)) {
                    options.app.viewport_mode = mode;
                } else {
                    std::fprintf(stderr,
                                 "moon-factory: unknown viewport '%s'\n", value);
                }
            }
        } else if (arg == "--no-integer") {
            options.app.integer_scale = false;
        } else if (arg == "--linear") {
            options.app.linear_filter = true;
        } else if (arg == "--no-ui") {
            options.app.show_ui = false;
        } else if (arg == "--skip-launcher") {
            options.skip_launcher = true;
        } else if (arg == "--auto-heal") {
            options.app.auto_heal = true;
        } else if (arg == "--heal-threshold") {
            if (const char* value = next("--heal-threshold")) {
                int threshold = 0;
                if (parse_int(value, &threshold)) {
                    options.app.heal_threshold = threshold;
                }
            }
        } else if (arg == "--auto-hook") {
            options.app.auto_hook = true;
        } else if (arg == "--python") {
            if (const char* value = next("--python")) options.app.python = value;
        } else if (arg == "--recompiler") {
            if (const char* value = next("--recompiler")) {
                options.app.recompiler = value;
            }
        } else if (!arg.empty() && arg[0] != '-') {
            options.app.rom_path = arg;
        } else {
            std::fprintf(stderr, "moon-factory: unknown option '%s'\n",
                         arg.c_str());
        }
    }
    if (options.app.repo_root.empty()) options.app.repo_root = ".";
    return options;
}

#if defined(MOON_FACTORY_WITH_LAUNCHER)
int run_launcher(SDL_Window* window, const std::string& repo_root,
                 std::string* rom_path, bool* quit) {
    (void)repo_root;
    *quit = false;

    std::string pref_dir;
    if (char* pref = SDL_GetPrefPath("moon-factory", "moon-factory")) {
        pref_dir = pref;
        SDL_free(pref);
    }
    const std::string config_path =
        pref_dir.empty() ? std::string() : pref_dir + "config.ini";
    const std::string keybinds_path =
        pref_dir.empty() ? std::string() : pref_dir + "keybinds.ini";

    RecompLauncherCSettings settings{};
    settings.output_method = 0;
    settings.window_scale = 1;
    settings.fullscreen = 0;
    settings.ignore_aspect = 0;
    settings.linear_filter = 0;
    settings.widescreen = 0;
    settings.enable_audio = 1;
    settings.audio_freq = 48000;
    settings.volume = 80;
    settings.player_src[0] = 1;  // keyboard
    settings.deadzone[0] = 20;
    settings.aspect_index = 0;

    RecompLauncherCGameInfo game{};
    launcher_profile_apply("nds", &game);
    game.name = "Rune Factory 3";
    game.region = "USA";
    static const char* const kKnownSha1[] = {kRomSha1};
    game.known_sha1_hex = kKnownSha1;
    game.num_known_sha1 = 1;
    game.num_players = 1;
    game.widescreen_supported = 0;
    game.aspect_mask = 0;
    game.config_path = config_path.empty() ? nullptr : config_path.c_str();
    game.keybinds_path =
        keybinds_path.empty() ? nullptr : keybinds_path.c_str();
    game.boxart_path = nullptr;

    char out_rom[4096] = {};
    const int result = recomp_launcher_run_on_window(
        window, kWindowTitle, &settings, &game, nullptr,
        rom_path->empty() ? nullptr : rom_path->c_str(), out_rom,
        sizeof(out_rom));
    switch (result) {
        case RECOMP_LAUNCHER_RESULT_LAUNCH:
            if (out_rom[0]) *rom_path = out_rom;
            return 0;
        case RECOMP_LAUNCHER_RESULT_QUIT:
        case RECOMP_LAUNCHER_RESULT_PROFILE:
            *quit = true;
            return 0;
        case RECOMP_LAUNCHER_RESULT_RELAUNCH:
        case RECOMP_LAUNCHER_RESULT_UNAVAILABLE:
        default:
            // Unavailable (missing assets/GL) behaves like a skipped launcher.
            return 0;
    }
}
#endif  // MOON_FACTORY_WITH_LAUNCHER

}  // namespace

int main(int argc, char** argv) {
    SDL_SetMainReady();
    CliOptions cli = parse_cli(argc, argv);
    if (cli.help) {
        print_usage(argc > 0 ? argv[0] : "moon-factory");
        return 0;
    }

    if (!file_exists(cli.app.rom_path) && cli.app.core.kind != moon::CoreKind::Mock) {
        std::fprintf(stderr,
                     "moon-factory: warning: ROM not found at %s\n"
                     "  the TCP core still works; pass --mock for the demo\n",
                     cli.app.rom_path.c_str());
    }

    if (!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_GAMEPAD | SDL_INIT_SENSOR)) {
        std::fprintf(stderr, "moon-factory: SDL_Init failed: %s\n",
                     SDL_GetError());
        return 1;
    }

    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 3);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 3);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK,
                        SDL_GL_CONTEXT_PROFILE_CORE);
    SDL_GL_SetAttribute(SDL_GL_DOUBLEBUFFER, 1);
    SDL_GL_SetAttribute(SDL_GL_DEPTH_SIZE, 0);
    SDL_GL_SetAttribute(SDL_GL_STENCIL_SIZE, 0);

    SDL_Window* window = SDL_CreateWindow(
        kWindowTitle, 1280, 760,
        SDL_WINDOW_OPENGL | SDL_WINDOW_RESIZABLE |
            SDL_WINDOW_HIGH_PIXEL_DENSITY);
    if (!window) {
        std::fprintf(stderr, "moon-factory: SDL_CreateWindow failed: %s\n",
                     SDL_GetError());
        SDL_Quit();
        return 1;
    }
    SDL_SetWindowMinimumSize(window, 800, 600);

#if defined(MOON_FACTORY_WITH_LAUNCHER)
    if (!cli.skip_launcher && cli.app.core.kind != moon::CoreKind::Mock) {
        bool quit = false;
        run_launcher(window, cli.app.repo_root, &cli.app.rom_path, &quit);
        if (quit) {
            SDL_DestroyWindow(window);
            SDL_Quit();
            return 0;
        }
        if (cli.app.rom_path.empty()) {
            cli.app.rom_path = cli.app.repo_root + "/rom/rf3-usa.nds";
        }
    }
#endif

    moon::App app;
    std::string error;
    if (!app.init(window, cli.app, &error)) {
        std::fprintf(stderr, "moon-factory: initialisation failed: %s\n",
                     error.c_str());
        SDL_DestroyWindow(window);
        SDL_Quit();
        return 1;
    }

    SDL_SetWindowTitle(window, kWindowTitle);

    while (app.alive()) {
        SDL_Event event;
        while (SDL_PollEvent(&event)) app.handle_event(event);
        if (SDL_GetWindowFlags(window) & SDL_WINDOW_MINIMIZED) {
            SDL_Delay(10);
            continue;
        }
        app.frame();
    }

    app.shutdown();
    SDL_DestroyWindow(window);
    SDL_Quit();
    return 0;
}
