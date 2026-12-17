// hooks.h — self-recording hook catalog.
#pragma once

#include <cstdint>
#include <mutex>
#include <string>
#include <vector>

#include "moon/core.h"

namespace moon {

struct HookInfo {
    std::string id;
    std::string name;
    std::string category;
    std::string description;
    std::string module;
    uint32_t address = 0;
    std::string mode;       // arm / thumb / any
    std::string source;     // seed / auto / manual
    bool enabled = true;
    std::string created;
    std::string note;
};

class HookRegistry {
public:
    HookRegistry(std::string repo_root, std::string catalog_path);

    void load(std::string* error);
    const std::vector<HookInfo>& hooks() const { return hooks_; }
    std::vector<std::string> categories() const;

    // Record a hook. Missing name/category/description/module fields are
    // filled from the address and runtime evidence, then the catalog JSONL is
    // appended. Returns the stored record; empty id means failure.
    HookInfo record(HookInfo hook, std::string* error);

    // Convenience used by the automatic recorder when Tier-3/overlay coverage
    // reports a first hit.
    HookInfo record_from_coverage(const CoverageEntry& entry,
                                  const std::string& source,
                                  std::string* error);

    // Suggests metadata without writing anything (used by the UI preview).
    HookInfo suggest(int cpu, uint32_t pc, bool thumb, uint64_t hits = 0,
                     uint32_t caller = 0) const;

    bool has_address(int cpu, uint32_t pc, const std::string& mode) const;
    bool busy() const { return busy_; }
    size_t size() const;
    const std::string& path() const { return path_; }
    std::string last_error() const;

private:
    bool append(const HookInfo& hook);
    static std::string make_id(const HookInfo& hook);
    static std::string utc_now();
    std::string module_for_pc(uint32_t pc) const;
    std::string category_for_pc(uint32_t pc, const std::string& module,
                                uint64_t hits) const;

    std::string repo_root_;
    std::string path_;
    mutable std::mutex mutex_;
    std::vector<HookInfo> hooks_;
    bool busy_ = false;
    std::string last_error_;
};

// Generated catalog accessors (build-time codegen from records/hooks).
struct GeneratedHook {
    const char* id;
    const char* name;
    const char* category;
    const char* description;
    const char* module;
    uint32_t address;
    const char* mode;
    bool enabled;
};
const GeneratedHook* generated_hooks();
size_t generated_hook_count();

}  // namespace moon
