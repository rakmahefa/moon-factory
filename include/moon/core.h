// core.h — the guest-execution boundary used by the SingleScreen host.
//
// Two implementations ship today:
//   MockCore  — dependency-free demo/test pattern, no ROM or BIOS required.
//   TcpCore   — attaches to ndsrecomp's line-delimited JSON debug server and
//               drives/observes the real recompiled runtime.
//
// The host never links the ndsrecomp runner directly (it is a monolithic
// executable). Keeping execution behind this interface means the UI, heal
// recorder and hook catalog work identically against the demo, an oracle, or a
// future in-process runtime.
#pragma once

#include <array>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace moon {

constexpr int kScreenW = 256;
constexpr int kScreenH = 192;
constexpr int kScreenPixels = kScreenW * kScreenH;

struct Frame {
    std::array<uint8_t, kScreenPixels * 4> rgba{};
    uint64_t sequence = 0;
};
using FramePtr = std::shared_ptr<const Frame>;

enum class Screen {
    Top = 0,
    Bottom = 1,
};

struct InputState {
    uint16_t keys = 0;
    bool touch_down = false;
    int touch_x = 0;
    int touch_y = 0;
};

enum class CoreKind {
    Mock,
    Tcp,
};

struct CoreConfig {
    CoreKind kind = CoreKind::Mock;
    std::string rom_path;
    std::string host = "127.0.0.1";
    int port = 19842;
    bool drive_frames = false;   // serve mode: host owns the frame clock
    int fps = 60;
    std::string dispatch_log;    // optional ndsrecomp dispatch_misses-*.log
    bool verify_rom_sha1 = true;
};

struct CoreStatus {
    bool connected = false;
    bool running = false;
    bool driving = false;
    std::string detail = "not started";
    uint64_t frames = 0;
    uint64_t vblanks = 0;
    uint64_t coverage_entries = 0;
    uint64_t dispatch_misses = 0;
    double fps = 0.0;
};

// One Tier-3/overlay first-hit observation from ndsrecomp. `bytes` are the
// first bytes at the target PC, read back through the debug server; they let
// the offline healer identify which of several overlays sharing a load address
// is actually resident.
struct CoverageEntry {
    int cpu = 9;             // 9 or 7
    uint32_t pc = 0;
    uint32_t caller = 0;
    bool thumb = false;
    uint8_t kind = 0;        // ndsrecomp: 1 root, 2 call, 3 indirect
    uint64_t hits = 0;
    std::array<uint8_t, 24> bytes{};
    size_t bytes_len = 0;
};

struct DispatchMiss {
    int cpu = 9;
    uint32_t pc = 0;
    uint32_t caller = 0;
    bool thumb = false;
    std::string raw;         // original log block, for the audit trail
};

struct CoreEvents {
    std::vector<CoverageEntry> coverage;
    std::vector<DispatchMiss> dispatch_misses;
};

class Core {
public:
    virtual ~Core() = default;

    virtual bool start(const CoreConfig& config, std::string* error) = 0;
    virtual void stop() = 0;
    virtual void set_input(const InputState& input) = 0;

    virtual FramePtr latest_frame(Screen screen) = 0;
    // Fills `events` with observations since the previous call. Thread-safe.
    virtual void poll_events(CoreEvents* events) = 0;
    virtual CoreStatus status() const = 0;
    virtual const char* name() const = 0;

    // Debug convenience used by the heal recorder. Implementations may return
    // false when the backend has no guest-memory access.
    virtual bool read_memory(int cpu, uint32_t address, size_t length,
                             std::vector<uint8_t>* out) {
        (void)cpu;
        (void)address;
        (void)length;
        (void)out;
        return false;
    }
};

std::unique_ptr<Core> make_mock_core();
std::unique_ptr<Core> make_tcp_core();

}  // namespace moon
