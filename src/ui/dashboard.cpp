#include "app.h"

#include <SDL3/SDL.h>

#include <algorithm>
#include <cfloat>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

#include <imgui.h>

#include "moon/geometry.h"

namespace moon {
namespace {

constexpr float kSidebarWidth = 440.0f;

void copy_text(char* dest, size_t size, const std::string& value) {
    if (!dest || size == 0) return;
    std::snprintf(dest, size, "%s", value.c_str());
}

const char* record_status_color(const std::string& status) {
    if (status == "recorded") return "recorded";
    if (status == "config_written") return "configured";
    if (status == "healed") return "healed";
    if (status == "needs_review") return "review";
    if (status == "excluded") return "excluded";
    if (status == "failed") return "failed";
    return status.c_str();
}

ImVec4 status_tint(const std::string& status) {
    if (status == "healed") return ImVec4(0.55f, 0.95f, 0.65f, 1.0f);
    if (status == "config_written") return ImVec4(0.6f, 0.85f, 1.0f, 1.0f);
    if (status == "recorded") return ImVec4(0.95f, 0.82f, 0.45f, 1.0f);
    if (status == "needs_review") return ImVec4(1.0f, 0.62f, 0.45f, 1.0f);
    if (status == "excluded") return ImVec4(0.68f, 0.68f, 0.76f, 1.0f);
    if (status == "failed") return ImVec4(1.0f, 0.38f, 0.42f, 1.0f);
    return ImVec4(0.82f, 0.82f, 0.88f, 1.0f);
}

void help_marker(const char* text) {
    ImGui::SameLine();
    ImGui::TextDisabled("(?)");
    if (ImGui::IsItemHovered()) {
        ImGui::BeginTooltip();
        ImGui::PushTextWrapPos(ImGui::GetFontSize() * 28.0f);
        ImGui::TextUnformatted(text);
        ImGui::PopTextWrapPos();
        ImGui::EndTooltip();
    }
}

}  // namespace

void App::draw_dashboard() {
    int window_w = 0;
    int window_h = 0;
    SDL_GetWindowSizeInPixels(window_, &window_w, &window_h);
    const float width = std::min(kSidebarWidth,
                                 static_cast<float>(window_w) - 24.0f);
    const float height = static_cast<float>(window_h) - 20.0f;
    ImGui::SetNextWindowPos(ImVec2(10.0f, 10.0f), ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowSize(ImVec2(width, height), ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowSizeConstraints(ImVec2(340.0f, 360.0f),
                                        ImVec2(kSidebarWidth, FLT_MAX));

    const ImGuiWindowFlags flags =
        ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoBringToFrontOnFocus;
    if (!ImGui::Begin("moon-factory", &show_ui_, flags)) {
        ImGui::End();
        return;
    }

    ImGui::TextColored(ImVec4(0.78f, 0.74f, 1.0f, 1.0f),
                       "MOON FACTORY");
    ImGui::SameLine();
    ImGui::TextDisabled("Rune Factory 3 · static recompilation lab");
    ImGui::TextWrapped("%s", status_line().c_str());
    const CoreStatus status = core_ ? core_->status() : CoreStatus{};
    ImGui::Text("fps %.1f   frames %llu   coverage %llu   misses %llu", fps_,
                static_cast<unsigned long long>(status.frames),
                static_cast<unsigned long long>(status.coverage_entries),
                static_cast<unsigned long long>(status.dispatch_misses));
    ImGui::Separator();

    if (ImGui::BeginTabBar("moon-tabs",
                           ImGuiTabBarFlags_Reorderable |
                               ImGuiTabBarFlags_AutoSelectNewTabs)) {
        if (ImGui::BeginTabItem("Session")) {
            draw_session_panel();
            ImGui::EndTabItem();
        }
        if (ImGui::BeginTabItem("First hits")) {
            draw_heal_panel();
            ImGui::EndTabItem();
        }
        if (ImGui::BeginTabItem("Hooks")) {
            draw_hooks_panel();
            ImGui::EndTabItem();
        }
        if (ImGui::BeginTabItem("Log")) {
            draw_log_panel();
            ImGui::EndTabItem();
        }
        if (ImGui::BeginTabItem("About")) {
            draw_about_panel();
            ImGui::EndTabItem();
        }
        ImGui::EndTabBar();
    }
    ImGui::End();
}

void App::draw_session_panel() {
    ImGui::SeparatorText("Presentation");
    int screen = screen_bottom_ ? 1 : 0;
    if (ImGui::RadioButton("Top screen", screen == 0)) screen_bottom_ = false;
    ImGui::SameLine();
    if (ImGui::RadioButton("Bottom screen", screen == 1)) screen_bottom_ = true;

    int mode = static_cast<int>(viewport_mode_);
    const char* modes[] = {"original", "landscape", "portrait"};
    if (ImGui::Combo("Viewport", &mode, modes, IM_ARRAYSIZE(modes))) {
        viewport_mode_ = static_cast<ViewportMode>(mode);
        log(std::string("viewport: ") + viewport_mode_name(viewport_mode_));
    }
    help_marker(
        "original: native orientation, integer scale, centred.\n"
        "landscape: native orientation, aspect-fit.\n"
        "portrait: content rotated 90 degrees clockwise to fit a tall "
        "window.\n"
        "SingleScreen always presents exactly one DS screen.");
    ImGui::Checkbox("Integer scale", &integer_scale_);
    ImGui::Checkbox("Linear filtering", &linear_filter_);
    if (ImGui::Button("Swap screen (F5/F6)")) {
        screen_bottom_ = !screen_bottom_;
    }
    ImGui::SameLine();
    if (ImGui::Button("Next viewport (F2)")) {
        viewport_mode_ = static_cast<ViewportMode>(
            (static_cast<int>(viewport_mode_) + 1) % 3);
    }

    ImGui::SeparatorText("Core");
    const char* backends[] = {"mock (built-in demo)", "tcp (ndsrecomp debug server)"};
    ImGui::Combo("Backend", &core_kind_edit_, backends, IM_ARRAYSIZE(backends));
    if (core_kind_edit_ == 0) {
        ImGui::TextDisabled("No ROM or BIOS needed; exercises the full UI.");
    } else {
        ImGui::InputText("Host", host_edit_, sizeof(host_edit_));
        ImGui::InputInt("Port", &port_edit_);
        ImGui::Checkbox("Host clocks frames", &drive_frames_);
        help_marker(
            "Attach mode (off) leaves the runner's own scheduler in charge. "
            "Host-clock mode advances the guest by exactly one vblank per "
            "presented frame, which keeps the desktop loop and the guest in "
            "lockstep.");
        ImGui::InputText("Dispatch-miss log", dispatch_log_edit_,
                         sizeof(dispatch_log_edit_));
        help_marker(
            "ndsrecomp writes dispatch_misses-<stamp>.log when diagnostics "
            "are enabled. Point this at that file and new blocks are imported "
            "as first-hit records automatically.");
    }
    if (ImGui::Button("Apply / reconnect")) apply_core_config();
    ImGui::SameLine();
    if (ImGui::Button("Reload records")) {
        std::string error;
        if (heal_) heal_->reload(&error);
        if (hooks_) hooks_->load(&error);
        log("records reloaded");
    }

    ImGui::SeparatorText("Self-improvement");
    ImGui::Checkbox("Auto-heal first hits", &auto_heal_);
    help_marker(
        "When the pending-record count reaches the threshold, run "
        "tools/heal.py --apply. The tool verifies the recorded bytes against "
        "the extracted overlays, appends entry points to the module configs, "
        "rebuilds the affected banks, and marks the records healed.");
    ImGui::SetNextItemWidth(180.0f);
    ImGui::SliderInt("Heal threshold", &heal_threshold_, 1, 64);
    ImGui::Checkbox("Auto-record hooks", &auto_hook_);
    help_marker(
        "Every new Tier-3 first hit is also described and categorised into "
        "records/hooks/catalog.jsonl. A build regenerates the C++ hook "
        "catalog from that file.");
    if (ImGui::Button("Heal now")) start_heal();
    ImGui::SameLine();
    if (ImGui::Button("Regenerate hooks")) start_hook_codegen();

    ImGui::SeparatorText("ROM");
    ImGui::TextWrapped("path: %s",
                       options_.rom_path.empty()
                           ? "(none selected)"
                           : options_.rom_path.c_str());
    ImGui::TextDisabled(
        "expected: Rune Factory 3 (USA) · RUNEFACTORY3 · BRFE");
    ImGui::TextDisabled(
        "sha1: 121b5dfdde869e828f9dfbb2f139e970bf25a8b8");

    ImGui::SeparatorText("Shortcuts");
    ImGui::TextDisabled(
        "F1 UI   F2 viewport   F5 top   F6 bottom   F7 integer   F8 filter\n"
        "X=A  Z=B  Enter=Start  Backspace=Select  WASD=d-pad  Q/W=L/R  S/A=X/Y\n"
        "Left mouse on the bottom screen maps to the stylus.");
}

void App::draw_heal_panel() {
    if (!heal_) {
        ImGui::TextDisabled("heal recorder unavailable");
        return;
    }
    const size_t total = heal_->record_count();
    const size_t pending = heal_->pending_count();
    ImGui::Text("%zu record(s), %zu pending", total, pending);
    ImGui::SameLine();
    if (ImGui::Button("Heal now")) start_heal();
    ImGui::SameLine();
    if (ImGui::Button("Reload")) {
        std::string error;
        heal_->reload(&error);
        if (!error.empty()) log("heal reload: " + error);
    }
    ImGui::SameLine();
    ImGui::Checkbox("Pending only", &show_pending_only_);
    ImGui::TextWrapped(
        "A first hit is recorded verbatim (cpu, pc, mode, caller, hits and "
        "the bytes at the target). Healing verifies those bytes against the "
        "extracted overlay images so overlapping load addresses are resolved "
        "unambiguously before any config is edited.");

    const auto records = heal_->snapshot();
    if (ImGui::BeginTable("heal-records", 7,
                          ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg |
                              ImGuiTableFlags_ScrollY |
                              ImGuiTableFlags_SizingStretchProp,
                          ImVec2(0.0f, 300.0f))) {
        ImGui::TableSetupColumn("id", ImGuiTableColumnFlags_WidthFixed, 66.0f);
        ImGui::TableSetupColumn("cpu");
        ImGui::TableSetupColumn("pc");
        ImGui::TableSetupColumn("mode");
        ImGui::TableSetupColumn("module");
        ImGui::TableSetupColumn("status");
        ImGui::TableSetupColumn("hits");
        ImGui::TableHeadersRow();
        for (const HealRecord& record : records) {
            if (show_pending_only_ && record.status != "recorded") continue;
            ImGui::TableNextRow();
            ImGui::TableSetColumnIndex(0);
            ImGui::TextUnformatted(record.id.c_str());
            ImGui::TableSetColumnIndex(1);
            ImGui::TextUnformatted(record.cpu.c_str());
            ImGui::TableSetColumnIndex(2);
            ImGui::Text("0x%08X", record.pc);
            ImGui::TableSetColumnIndex(3);
            ImGui::TextUnformatted(record.mode.c_str());
            ImGui::TableSetColumnIndex(4);
            ImGui::TextUnformatted(record.module.empty()
                                       ? record.source.c_str()
                                       : record.module.c_str());
            ImGui::TableSetColumnIndex(5);
            ImGui::TextColored(status_tint(record.status), "%s",
                               record_status_color(record.status));
            ImGui::TableSetColumnIndex(6);
            ImGui::Text("%llu", static_cast<unsigned long long>(record.hits));
            if (ImGui::IsItemHovered() &&
                ImGui::IsMouseClicked(ImGuiMouseButton_Right)) {
                copy_text(hook_address_, sizeof(hook_address_),
                          [&] {
                              char buffer[16];
                              std::snprintf(buffer, sizeof(buffer), "0x%08X",
                                            record.pc);
                              return std::string(buffer);
                          }());
                hook_cpu_ = record.cpu == "arm7" ? 7 : 9;
                hook_thumb_ = record.mode == "thumb";
                hook_name_[0] = hook_category_[0] = hook_description_[0] = '\0';
                refresh_hook_form();
                hook_status_ = "prefilled from " + record.id;
            }
        }
        ImGui::EndTable();
    }
    ImGui::TextDisabled(
        "Right-click a row to prefill the hook form with that target.");

    if (!heal_log_.empty()) {
        ImGui::SeparatorText("Heal output");
        ImGui::BeginChild("heal-log", ImVec2(0.0f, 170.0f),
                          ImGuiChildFlags_Borders,
                          ImGuiWindowFlags_HorizontalScrollbar);
        ImGui::TextUnformatted(heal_log_.c_str());
        if (ImGui::GetScrollY() >= ImGui::GetScrollMaxY()) {
            ImGui::SetScrollHereY(1.0f);
        }
        ImGui::EndChild();
    }
}

void App::draw_hooks_panel() {
    if (!hooks_) {
        ImGui::TextDisabled("hook registry unavailable");
        return;
    }
    ImGui::Text("%zu hook(s) in %s", hooks_->size(), hooks_->path().c_str());
    if (ImGui::Button("Regenerate C++ catalog")) start_hook_codegen();
    ImGui::SameLine();
    if (ImGui::Button("Reload catalog")) {
        std::string error;
        hooks_->load(&error);
        if (!error.empty()) log("hook reload: " + error);
    }

    const auto categories = hooks_->categories();
    if (ImGui::BeginCombo("Category", selected_category_.empty()
                                       ? "all"
                                       : selected_category_.c_str())) {
        if (ImGui::Selectable("all", selected_category_.empty())) {
            selected_category_.clear();
        }
        for (const std::string& category : categories) {
            if (ImGui::Selectable(category.c_str(),
                                  selected_category_ == category)) {
                selected_category_ = category;
            }
        }
        ImGui::EndCombo();
    }

    const auto& all_hooks = hooks_->hooks();
    if (ImGui::BeginTable("hook-records", 6,
                          ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg |
                              ImGuiTableFlags_ScrollY |
                              ImGuiTableFlags_SizingStretchProp,
                          ImVec2(0.0f, 250.0f))) {
        ImGui::TableSetupColumn("address", ImGuiTableColumnFlags_WidthFixed,
                                84.0f);
        ImGui::TableSetupColumn("mode");
        ImGui::TableSetupColumn("module");
        ImGui::TableSetupColumn("category");
        ImGui::TableSetupColumn("source");
        ImGui::TableSetupColumn("name");
        ImGui::TableHeadersRow();
        for (const HookInfo& hook : all_hooks) {
            if (!selected_category_.empty() &&
                hook.category != selected_category_) {
                continue;
            }
            ImGui::TableNextRow();
            ImGui::TableSetColumnIndex(0);
            ImGui::Text("0x%08X", hook.address);
            if (ImGui::IsItemHovered() && !hook.description.empty()) {
                ImGui::BeginTooltip();
                ImGui::PushTextWrapPos(ImGui::GetFontSize() * 30.0f);
                ImGui::TextUnformatted(hook.description.c_str());
                if (!hook.note.empty()) ImGui::TextUnformatted(hook.note.c_str());
                ImGui::PopTextWrapPos();
                ImGui::EndTooltip();
            }
            ImGui::TableSetColumnIndex(1);
            ImGui::TextUnformatted(hook.mode.c_str());
            ImGui::TableSetColumnIndex(2);
            ImGui::TextUnformatted(hook.module.c_str());
            ImGui::TableSetColumnIndex(3);
            ImGui::TextUnformatted(hook.category.c_str());
            ImGui::TableSetColumnIndex(4);
            ImGui::TextUnformatted(hook.source.c_str());
            ImGui::TableSetColumnIndex(5);
            ImGui::TextUnformatted(hook.name.c_str());
        }
        ImGui::EndTable();
    }

    ImGui::SeparatorText("Record a hook");
    ImGui::InputText("Address", hook_address_, sizeof(hook_address_));
    if (ImGui::IsItemDeactivatedAfterEdit()) refresh_hook_form();
    ImGui::Combo("CPU", &hook_cpu_, "ARM9\0ARM7\0");
    ImGui::Checkbox("Thumb", &hook_thumb_);
    ImGui::SameLine();
    if (ImGui::Button("Suggest")) {
        hook_name_[0] = hook_category_[0] = hook_description_[0] = '\0';
        refresh_hook_form();
    }
    ImGui::InputText("Name", hook_name_, sizeof(hook_name_));
    ImGui::InputText("Category", hook_category_, sizeof(hook_category_));
    ImGui::InputTextMultiline("Description", hook_description_,
                              sizeof(hook_description_), ImVec2(-FLT_MIN, 60.0f));
    ImGui::InputText("Note", hook_note_, sizeof(hook_note_));
    if (ImGui::Button("Record hook")) add_hook_from_form();
    ImGui::SameLine();
    if (ImGui::Button("Prefill from address")) {
        const uint32_t address = static_cast<uint32_t>(
            std::strtoul(hook_address_, nullptr, 0));
        if (address && hooks_) {
            const HookInfo suggestion =
                hooks_->suggest(hook_cpu_, address, hook_thumb_);
            copy_text(hook_name_, sizeof(hook_name_), suggestion.name);
            copy_text(hook_category_, sizeof(hook_category_),
                      suggestion.category);
            copy_text(hook_description_, sizeof(hook_description_),
                      suggestion.description);
            hook_preview_ = suggestion;
        }
    }
    if (!hook_preview_.description.empty()) {
        ImGui::TextWrapped("%s", hook_preview_.description.c_str());
    }
    if (!hook_status_.empty()) {
        ImGui::TextColored(ImVec4(0.7f, 0.9f, 0.75f, 1.0f), "%s",
                           hook_status_.c_str());
    }
    if (!hook_log_.empty()) {
        ImGui::BeginChild("hook-log", ImVec2(0.0f, 110.0f),
                          ImGuiChildFlags_Borders,
                          ImGuiWindowFlags_HorizontalScrollbar);
        ImGui::TextUnformatted(hook_log_.c_str());
        ImGui::EndChild();
    }
}

void App::draw_log_panel() {
    if (ImGui::Button("Clear")) session_log_.clear();
    ImGui::SameLine();
    ImGui::TextDisabled("session log");
    ImGui::BeginChild("session-log", ImVec2(0.0f, 0.0f),
                      ImGuiChildFlags_Borders,
                      ImGuiWindowFlags_HorizontalScrollbar);
    ImGui::TextUnformatted(session_log_.c_str());
    if (ImGui::GetScrollY() >= ImGui::GetScrollMaxY()) {
        ImGui::SetScrollHereY(1.0f);
    }
    ImGui::EndChild();
}

void App::draw_about_panel() {
    ImGui::TextWrapped(
        "moon-factory is a static-recompilation harness for Rune Factory 3 "
        "(Nintendo DS, USA). It pairs ndsrecomp's ARM9/ARM7/overlay banks with "
        "a small SDL3 + Dear ImGui front end whose SingleScreen presentation "
        "shows one 256x192 DS screen at a time.");
    ImGui::SeparatorText("Self-improving recompilation");
    ImGui::TextWrapped(
        "The first time the guest reaches code that is not in a static bank, "
        "ndsrecomp either interprets it (Tier 3: writable RAM and resident "
        "overlays) or halts with a dispatch miss (static ARM9/ARM7 code). "
        "moon-factory records both observations with their bytes, caller and "
        "provenance in records/heal/functions.jsonl.");
    ImGui::TextWrapped(
        "Healing is deliberately offline and auditable: tools/heal.py checks "
        "the recorded bytes against the extracted overlay binaries, appends "
        "[[entry_point]] entries to the matching TOML, recompiles that module, "
        "and only then marks the record healed. Ambiguous hits are written to "
        "records/heal/needs_review.jsonl instead of guessing.");
    ImGui::SeparatorText("Hooks");
    ImGui::TextWrapped(
        "The hook catalog is the portage notebook. New coverage is described "
        "and categorised automatically, stored in records/hooks/catalog.jsonl, "
        "and compiled into generated/hooks/hook_catalog.generated.cpp on the "
        "next build. Categories are hints for humans; the description records "
        "what was actually observed, not what we hope it does.");
    ImGui::SeparatorText("Known limits");
    ImGui::TextWrapped(
        "- Static dispatch misses in ARM9/ARM7 main code are fatal by design; "
        "the recovery path is restart-after-heal.\n"
        "- Retail BIOS/firmware dumps are not included. The runner needs "
        "user-provided dumps or the generated FreeBIOS/firmware banks.\n"
        "- This is a research harness, not a redistributable game. ROMs and "
        "generated banks are never committed.");
    ImGui::SeparatorText("Keyboard");
    ImGui::TextDisabled(
        "F1 toggle UI · F2 cycle viewport · F5/F6 screen · F7 integer scale\n"
        "F8 linear filter · Esc quit when the UI is hidden");
}

}  // namespace moon
