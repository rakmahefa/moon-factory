#include "moon/heal.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <sstream>

#include "util/json_lite.h"

namespace moon {
namespace {

std::string hex_u32(uint32_t value) {
    char buffer[16];
    std::snprintf(buffer, sizeof(buffer), "0x%08X", value);
    return buffer;
}

std::string hex_u64(uint64_t value) {
    char buffer[24];
    std::snprintf(buffer, sizeof(buffer), "0x%llX",
                  static_cast<unsigned long long>(value));
    return buffer;
}

uint32_t parse_u32(const std::string& text) {
    if (text.empty()) return 0;
    char* end = nullptr;
    const unsigned long value = std::strtoul(text.c_str(), &end, 0);
    if (end == text.c_str()) return 0;
    return static_cast<uint32_t>(value);
}

}  // namespace

std::string heal_key(const std::string& cpu, uint32_t pc,
                     const std::string& mode) {
    return cpu + ":" + std::to_string(pc) + ":" + mode;
}

HealRecorder::HealRecorder(std::string repo_root, std::string records_path)
    : repo_root_(std::move(repo_root)), path_(std::move(records_path)) {
    namespace fs = std::filesystem;
    if (!path_.empty() && !fs::path(path_).is_absolute()) {
        path_ = (fs::path(repo_root_) / path_).string();
    }
}

HealRecorder::~HealRecorder() = default;

bool HealRecorder::load(std::string* error) {
    std::lock_guard<std::mutex> lock(mutex_);
    records_.clear();
    index_.clear();
    next_serial_ = 1;
    std::error_code ec;
    namespace fs = std::filesystem;
    fs::create_directories(fs::path(path_).parent_path(), ec);
    std::ifstream file(path_);
    if (!file) {
        if (error) error->clear();
        return true;
    }
    std::string line;
    while (std::getline(file, line)) {
        if (line.empty()) continue;
        HealRecord record;
        if (!parse_line(line, &record)) continue;
        if (record.id.rfind("mf-", 0) == 0) {
            const uint64_t serial = std::strtoull(record.id.c_str() + 3, nullptr, 10);
            next_serial_ = std::max(next_serial_, serial + 1);
        }
        const std::string key = heal_key(record.cpu, record.pc, record.mode);
        auto it = index_.find(key);
        if (it != index_.end()) {
            records_[it->second] = record;
        } else {
            index_[key] = records_.size();
            records_.push_back(record);
        }
    }
    if (error) error->clear();
    return true;
}

bool HealRecorder::parse_line(const std::string& line, HealRecord* out) const {
    std::map<std::string, std::string> fields;
    if (!jsonlite::parse_flat_object(line, &fields)) return false;
    auto get = [&fields](const std::string& key, const std::string& fallback) {
        auto it = fields.find(key);
        return it == fields.end() ? fallback : it->second;
    };
    out->id = get("id", "");
    out->source = get("source", "unknown");
    out->cpu = get("cpu", "arm9");
    out->pc = parse_u32(get("pc", "0"));
    out->mode = get("mode", "arm");
    out->caller = parse_u32(get("caller", "0"));
    out->hits = std::strtoull(get("hits", "0").c_str(), nullptr, 10);
    out->kind = static_cast<uint8_t>(std::strtoul(get("kind", "0").c_str(), nullptr, 10));
    out->bytes_hex = get("bytes", "");
    out->first_seen = get("first_seen", "");
    out->status = get("status", "recorded");
    out->module = get("module", "");
    out->note = get("note", "");
    return !out->id.empty() && out->pc != 0;
}

std::string HealRecorder::serialize(const HealRecord& record) const {
    std::ostringstream out;
    out << "{"
        << "\"id\":\"" << jsonlite::escape(record.id) << "\","
        << "\"source\":\"" << jsonlite::escape(record.source) << "\","
        << "\"cpu\":\"" << jsonlite::escape(record.cpu) << "\","
        << "\"pc\":\"" << hex_u32(record.pc) << "\","
        << "\"mode\":\"" << jsonlite::escape(record.mode) << "\","
        << "\"caller\":\"" << hex_u32(record.caller) << "\","
        << "\"hits\":" << record.hits << ","
        << "\"kind\":" << static_cast<unsigned>(record.kind) << ","
        << "\"bytes\":\"" << jsonlite::escape(record.bytes_hex) << "\","
        << "\"first_seen\":\"" << jsonlite::escape(record.first_seen) << "\","
        << "\"status\":\"" << jsonlite::escape(record.status) << "\","
        << "\"module\":\"" << jsonlite::escape(record.module) << "\","
        << "\"note\":\"" << jsonlite::escape(record.note) << "\"}";
    return out.str();
}

bool HealRecorder::append_unlocked(const HealRecord& record) {
    std::ofstream file(path_, std::ios::app);
    if (!file) {
        last_error_ = "cannot open " + path_ + " for append";
        return false;
    }
    file << serialize(record) << "\n";
    if (!file) {
        last_error_ = "write failed for " + path_;
        return false;
    }
    last_error_.clear();
    return true;
}

std::string HealRecorder::make_id(uint64_t serial) {
    char buffer[32];
    std::snprintf(buffer, sizeof(buffer), "mf-%06llu",
                  static_cast<unsigned long long>(serial));
    return buffer;
}

std::string HealRecorder::utc_now() {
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

bool HealRecorder::record_coverage(const CoverageEntry& entry,
                                   const std::string& source) {
    std::lock_guard<std::mutex> lock(mutex_);
    const std::string cpu = entry.cpu == 7 ? "arm7" : "arm9";
    const std::string mode = entry.thumb ? "thumb" : "arm";
    const std::string key = heal_key(cpu, entry.pc, mode);
    auto it = index_.find(key);
    if (it != index_.end()) {
        records_[it->second].hits = std::max(records_[it->second].hits,
                                              entry.hits);
        return false;
    }
    HealRecord record;
    record.id = make_id(next_serial_++);
    record.source = source;
    record.cpu = cpu;
    record.pc = entry.pc;
    record.mode = mode;
    record.caller = entry.caller;
    record.hits = entry.hits;
    record.kind = entry.kind;
    record.first_seen = utc_now();
    record.status = "recorded";
    if (entry.bytes_len) {
        static constexpr char kHex[] = "0123456789abcdef";
        record.bytes_hex.reserve(entry.bytes_len * 2);
        for (size_t i = 0; i < entry.bytes_len; ++i) {
            record.bytes_hex.push_back(kHex[entry.bytes[i] >> 4]);
            record.bytes_hex.push_back(kHex[entry.bytes[i] & 0xF]);
        }
    }
    index_[key] = records_.size();
    records_.push_back(record);
    append_unlocked(record);
    return true;
}

bool HealRecorder::record_dispatch_miss(const DispatchMiss& miss) {
    std::lock_guard<std::mutex> lock(mutex_);
    const std::string cpu = miss.cpu == 7 ? "arm7" : "arm9";
    const std::string mode = miss.thumb ? "thumb" : "arm";
    const std::string key = heal_key(cpu, miss.pc, mode);
    auto it = index_.find(key);
    if (it != index_.end()) return false;
    HealRecord record;
    record.id = make_id(next_serial_++);
    record.source = "dispatch_miss";
    record.cpu = cpu;
    record.pc = miss.pc;
    record.mode = mode;
    record.caller = miss.caller;
    record.kind = 0;
    record.first_seen = utc_now();
    record.status = "recorded";
    record.note = "static dispatch miss; add this entry point to the main bank";
    index_[key] = records_.size();
    records_.push_back(record);
    append_unlocked(record);
    return true;
}

bool HealRecorder::record_manual(int cpu, uint32_t pc, bool thumb,
                                 uint32_t caller, uint64_t hits,
                                 const std::string& note, std::string* error) {
    std::lock_guard<std::mutex> lock(mutex_);
    const std::string cpu_name = cpu == 7 ? "arm7" : "arm9";
    const std::string mode = thumb ? "thumb" : "arm";
    const std::string key = heal_key(cpu_name, pc, mode);
    auto it = index_.find(key);
    if (it != index_.end()) {
        if (error) *error = "a record for " + cpu_name + " " + hex_u32(pc) +
                            " (" + mode + ") already exists";
        return false;
    }
    HealRecord record;
    record.id = make_id(next_serial_++);
    record.source = "manual";
    record.cpu = cpu_name;
    record.pc = pc;
    record.mode = mode;
    record.caller = caller;
    record.hits = hits;
    record.kind = 0;
    record.first_seen = utc_now();
    record.status = "recorded";
    record.note = note;
    index_[key] = records_.size();
    records_.push_back(record);
    if (!append_unlocked(record)) {
        if (error) *error = last_error_;
        return false;
    }
    if (error) error->clear();
    return true;
}

size_t HealRecorder::pending_count() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return static_cast<size_t>(std::count_if(
        records_.begin(), records_.end(), [](const HealRecord& r) {
            return r.status == "recorded";
        }));
}

size_t HealRecorder::record_count() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return records_.size();
}

std::vector<HealRecord> HealRecorder::snapshot() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return records_;
}

std::string HealRecorder::last_error() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return last_error_;
}

bool HealRecorder::reload(std::string* error) {
    return load(error);
}

}  // namespace moon
