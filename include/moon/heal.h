// heal.h — append-only first-hit records and the host-side heal session.
#pragma once

#include <cstdint>
#include <map>
#include <mutex>
#include <string>
#include <vector>

#include "moon/core.h"

namespace moon {

struct HealRecord {
    std::string id;
    std::string source;          // "tier3", "dispatch_miss", "manual", "mock"
    std::string cpu;             // "arm9" / "arm7"
    uint32_t pc = 0;
    std::string mode;            // "arm" / "thumb"
    uint32_t caller = 0;
    uint64_t hits = 0;
    uint8_t kind = 0;
    std::string bytes_hex;
    std::string first_seen;
    std::string status;          // recorded, config_written, healed, needs_review...
    std::string module;
    std::string note;
};

class HealRecorder {
public:
    HealRecorder(std::string repo_root, std::string records_path);
    ~HealRecorder();

    bool load(std::string* error);
    // Returns true when a new record was appended. Duplicate (cpu,pc,mode)
    // observations are merged in memory but not rewritten.
    bool record_coverage(const CoverageEntry& entry, const std::string& source);
    bool record_dispatch_miss(const DispatchMiss& miss);
    bool record_manual(int cpu, uint32_t pc, bool thumb, uint32_t caller,
                       uint64_t hits, const std::string& note,
                       std::string* error);

    size_t pending_count() const;
    size_t record_count() const;
    std::string records_path() const { return path_; }

    std::vector<HealRecord> snapshot() const;
    std::string last_error() const;

    // Called by the app after an external heal process finishes; reloads the
    // rewritten file so statuses and module assignments show up in the UI.
    bool reload(std::string* error);

private:
    bool append_unlocked(const HealRecord& record);
    static std::string make_id(uint64_t serial);
    static std::string utc_now();
    bool parse_line(const std::string& line, HealRecord* out) const;
    std::string serialize(const HealRecord& record) const;

    std::string repo_root_;
    std::string path_;
    mutable std::mutex mutex_;
    std::vector<HealRecord> records_;
    std::map<std::string, size_t> index_;  // cpu:pc:mode -> index
    uint64_t next_serial_ = 1;
    std::string last_error_;
};

std::string heal_key(const std::string& cpu, uint32_t pc,
                     const std::string& mode);

}  // namespace moon
