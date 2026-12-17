#include "moon/hooks.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <sstream>

#include "hook_catalog.generated.h"
#include "util/json_lite.h"

namespace moon {
namespace {

std::string hex_addr(uint32_t value) {
    char buffer[16];
    std::snprintf(buffer, sizeof(buffer), "0x%08X", value);
    return buffer;
}

uint32_t parse_addr(const std::string& text) {
    if (text.empty()) return 0;
    char* end = nullptr;
    const unsigned long value = std::strtoul(text.c_str(), &end, 0);
    if (end == text.c_str()) return 0;
    return static_cast<uint32_t>(value);
}

std::string lower(std::string text) {
    for (char& c : text) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return text;
}

struct ModuleRange {
    std::string id;
    std::string kind;
    uint32_t start = 0;
    uint32_t end = 0;
};

std::vector<ModuleRange> load_modules(const std::string& repo_root) {
    std::vector<ModuleRange> result;
    const std::string path =
        (std::filesystem::path(repo_root) / "config/rf3/manifest.json").string();
    std::ifstream file(path);
    if (!file) return result;
    std::stringstream buffer;
    buffer << file.rdbuf();
    const std::string text = buffer.str();
    std::vector<std::string> objects;
    if (!jsonlite::array_objects(text, "modules", &objects)) return result;
    for (const std::string& object : objects) {
        std::string id;
        std::string kind;
        std::string load;
        std::string size;
        if (!jsonlite::get_string(object, "id", &id)) continue;
        jsonlite::get_string(object, "kind", &kind);
        jsonlite::get_string(object, "load_address", &load);
        jsonlite::get_string(object, "size", &size);
        if (load.empty() || size.empty()) continue;
        ModuleRange range;
        range.id = id;
        range.kind = kind;
        range.start = parse_addr(load);
        range.end = range.start + parse_addr(size);
        if (range.end > range.start) result.push_back(std::move(range));
    }
    return result;
}

}  // namespace

std::string HookRegistry::utc_now() {
    const auto now = std::chrono::system_clock::now();
    const std::time_t t = std::chrono::system_clock::to_time_t(now);
    std::tm tm{};
#if defined(_WIN32)
    gmtime_s(&tm, &t);
#else
    gmtime_r(&t, &tm);
#endif
    char buffer[32];
    std::strftime(buffer, sizeof(buffer), "%Y-%m-%dT%H:%M:%SZ", &tm);
    return buffer;
}

HookRegistry::HookRegistry(std::string repo_root, std::string catalog_path)
    : repo_root_(std::move(repo_root)), path_(std::move(catalog_path)) {
    namespace fs = std::filesystem;
    if (!path_.empty() && !fs::path(path_).is_absolute()) {
        path_ = (fs::path(repo_root_) / path_).string();
    }
}

void HookRegistry::load(std::string* error) {
    std::lock_guard<std::mutex> lock(mutex_);
    hooks_.clear();
    std::map<std::string, size_t> by_id;
    for (size_t i = 0; i < generated_hook_count(); ++i) {
        const GeneratedHook& gen = generated_hooks()[i];
        HookInfo hook;
        hook.id = gen.id ? gen.id : "";
        hook.name = gen.name ? gen.name : "";
        hook.category = gen.category ? gen.category : "";
        hook.description = gen.description ? gen.description : "";
        hook.module = gen.module ? gen.module : "";
        hook.address = gen.address;
        hook.mode = gen.mode ? gen.mode : "arm";
        hook.enabled = gen.enabled;
        hook.source = "seed";
        if (hook.id.empty()) continue;
        by_id[hook.id] = hooks_.size();
        hooks_.push_back(std::move(hook));
    }

    std::ifstream file(path_);
    std::string line;
    while (std::getline(file, line)) {
        if (line.empty()) continue;
        std::map<std::string, std::string> fields;
        if (!jsonlite::parse_flat_object(line, &fields)) continue;
        HookInfo hook;
        auto get = [&fields](const char* key, const char* fallback) {
            auto it = fields.find(key);
            return it == fields.end() ? std::string(fallback) : it->second;
        };
        hook.id = get("id", "");
        hook.name = get("name", "");
        hook.category = get("category", "");
        hook.description = get("description", "");
        hook.module = get("module", "");
        hook.address = parse_addr(get("address", "0"));
        hook.mode = get("mode", "arm");
        hook.source = get("source", "manual");
        hook.enabled = get("enabled", "true") != "false";
        hook.created = get("created", "");
        hook.note = get("note", "");
        if (hook.id.empty()) continue;
        auto it = by_id.find(hook.id);
        if (it != by_id.end()) {
            hooks_[it->second] = std::move(hook);
        } else {
            by_id[hook.id] = hooks_.size();
            hooks_.push_back(std::move(hook));
        }
    }
    if (error) error->clear();
}

std::vector<std::string> HookRegistry::categories() const {
    static const char* const order[] = {
        "boot", "core", "interrupt", "overlay", "graphics", "audio",
        "input", "filesystem", "arm7", "runtime", "hot", "gameplay", "unknown"};
    std::set<std::string> present;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        for (const HookInfo& hook : hooks_) present.insert(hook.category);
    }
    std::vector<std::string> out;
    for (const char* category : order) {
        if (present.erase(category)) out.emplace_back(category);
    }
    out.insert(out.end(), present.begin(), present.end());
    return out;
}

std::string HookRegistry::module_for_pc(uint32_t pc) const {
    const auto ranges = load_modules(repo_root_);
    const ModuleRange* best = nullptr;
    for (const ModuleRange& range : ranges) {
        if (pc >= range.start && pc < range.end) {
            if (!best || (range.end - range.start) < (best->end - best->start)) {
                best = &range;
            }
        }
    }
    if (best) return best->id;
    if (pc >= 0xFFFF0000u || pc < 0x00004000u) return "bios";
    if (pc >= 0x02000000u && pc < 0x02400000u) return "ram";
    return "unknown";
}

std::string HookRegistry::category_for_pc(uint32_t pc, const std::string& module,
                                          uint64_t hits) const {
    if (pc >= 0xFFFF0000u || pc < 0x00004000u) return "interrupt";
    if (module.rfind("ov", 0) == 0) return "overlay";
    if (module == "arm7") return "arm7";
    if (pc >= 0x02000000u && pc < 0x02001000u) return "boot";
    if (hits >= 1000) return "hot";
    if (module == "arm9") return "runtime";
    return "unknown";
}

HookInfo HookRegistry::suggest(int cpu, uint32_t pc, bool thumb, uint64_t hits,
                               uint32_t caller) const {
    HookInfo hook;
    const std::string cpu_name = cpu == 7 ? "arm7" : "arm9";
    hook.address = pc;
    hook.mode = thumb ? "thumb" : "arm";
    hook.module = module_for_pc(pc);
    hook.category = category_for_pc(pc, hook.module, hits);
    hook.name = cpu_name + "_" + hex_addr(pc);
    hook.source = "auto";
    hook.enabled = true;
    std::ostringstream description;
    description << "Runtime-discovered " << cpu_name << " " << hook.mode
                << " function at " << hex_addr(pc) << " (module "
                << hook.module << ").";
    if (hits) description << " Observed " << hits << " Tier-3 hit(s).";
    if (caller) description << " First caller " << hex_addr(caller) << ".";
    description << " Recorded by moon-factory's self-improving hook harness;"
                << " add a human-readable note when its behaviour is known.";
    hook.description = description.str();
    return hook;
}

std::string HookRegistry::make_id(const HookInfo& hook) {
    std::ostringstream out;
    out << "mfhook." << lower(hook.module.empty() ? "unknown" : hook.module)
        << "." << std::hex << hook.address << "." << lower(hook.mode);
    return out.str();
}

bool HookRegistry::append(const HookInfo& hook) {
    namespace fs = std::filesystem;
    std::error_code ec;
    fs::create_directories(fs::path(path_).parent_path(), ec);
    std::ofstream file(path_, std::ios::app);
    if (!file) {
        last_error_ = "cannot open hook catalog " + path_;
        return false;
    }
    file << "{"
         << "\"id\":\"" << jsonlite::escape(hook.id) << "\","
         << "\"name\":\"" << jsonlite::escape(hook.name) << "\","
         << "\"category\":\"" << jsonlite::escape(hook.category) << "\","
         << "\"description\":\"" << jsonlite::escape(hook.description) << "\","
         << "\"module\":\"" << jsonlite::escape(hook.module) << "\","
         << "\"address\":\"" << hex_addr(hook.address) << "\","
         << "\"mode\":\"" << jsonlite::escape(hook.mode) << "\","
         << "\"source\":\"" << jsonlite::escape(hook.source) << "\","
         << "\"enabled\":" << (hook.enabled ? "true" : "false") << ","
         << "\"created\":\"" << jsonlite::escape(hook.created) << "\","
         << "\"note\":\"" << jsonlite::escape(hook.note) << "\"}\n";
    if (!file) {
        last_error_ = "write failed for " + path_;
        return false;
    }
    last_error_.clear();
    return true;
}

HookInfo HookRegistry::record(HookInfo hook, std::string* error) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (hook.address == 0) {
        last_error_ = "hook address is required";
        if (error) *error = last_error_;
        return {};
    }
    if (hook.mode.empty()) hook.mode = "arm";
    hook.mode = lower(hook.mode);
    if (hook.mode != "arm" && hook.mode != "thumb" && hook.mode != "any") {
        last_error_ = "hook mode must be arm, thumb or any";
        if (error) *error = last_error_;
        return {};
    }
    if (hook.module.empty()) hook.module = module_for_pc(hook.address);
    if (hook.category.empty()) {
        hook.category = category_for_pc(hook.address, hook.module, 0);
    }
    if (hook.name.empty()) {
        hook.name = std::string("hook_") + hook.mode + "_" + hex_addr(hook.address);
    }
    if (hook.description.empty()) {
        hook.description = "Hook recorded at " + hex_addr(hook.address) +
                           " (" + hook.module + ", " + hook.mode +
                           "). Describe the observed behaviour here.";
    }
    if (hook.id.empty()) hook.id = make_id(hook);
    if (hook.created.empty()) hook.created = utc_now();
    if (hook.source.empty()) hook.source = "manual";
    for (const HookInfo& existing : hooks_) {
        if (existing.id == hook.id ||
            (existing.address == hook.address && existing.mode == hook.mode &&
             existing.module == hook.module)) {
            last_error_ = "hook already recorded for " +
                          hex_addr(hook.address) + " (" + hook.mode + ")";
            if (error) *error = last_error_;
            return existing;
        }
    }
    if (!append(hook)) {
        if (error) *error = last_error_;
        return {};
    }
    hooks_.push_back(hook);
    if (error) error->clear();
    return hook;
}

HookInfo HookRegistry::record_from_coverage(const CoverageEntry& entry,
                                            const std::string& source,
                                            std::string* error) {
    HookInfo hook = suggest(entry.cpu, entry.pc, entry.thumb, entry.hits,
                            entry.caller);
    hook.source = source.empty() ? "auto" : source;
    return record(std::move(hook), error);
}

bool HookRegistry::has_address(int cpu, uint32_t pc,
                               const std::string& mode) const {
    (void)cpu;
    const std::string want = lower(mode);
    std::lock_guard<std::mutex> lock(mutex_);
    return std::any_of(hooks_.begin(), hooks_.end(), [&](const HookInfo& hook) {
        return hook.address == pc &&
               (hook.mode == want || hook.mode == "any");
    });
}

size_t HookRegistry::size() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return hooks_.size();
}

std::string HookRegistry::last_error() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return last_error_;
}

}  // namespace moon
