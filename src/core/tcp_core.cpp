#include "moon/core.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <unordered_set>
#include <vector>

#include "util/json_lite.h"

#if defined(_WIN32)
#include <winsock2.h>
#include <ws2tcpip.h>
using Socket = SOCKET;
static constexpr Socket kInvalidSocket = INVALID_SOCKET;
#else
#include <arpa/inet.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>
using Socket = int;
static constexpr Socket kInvalidSocket = -1;
#endif

namespace moon {
namespace {

using namespace std::chrono_literals;
using jsonlite::get_bool;
using jsonlite::get_string;
using jsonlite::get_u64;

bool decode_hex(std::string_view hex, std::vector<uint8_t>* out) {
    if (!out || (hex.size() & 1u) != 0u) return false;
    out->resize(hex.size() / 2);
    auto nibble = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        return -1;
    };
    for (size_t i = 0; i < out->size(); ++i) {
        const int hi = nibble(hex[i * 2]);
        const int lo = nibble(hex[i * 2 + 1]);
        if (hi < 0 || lo < 0) return false;
        (*out)[i] = static_cast<uint8_t>((hi << 4) | lo);
    }
    return true;
}

std::string hex_encode(const uint8_t* data, size_t size) {
    static constexpr char kHex[] = "0123456789abcdef";
    std::string out;
    out.resize(size * 2);
    for (size_t i = 0; i < size; ++i) {
        out[i * 2] = kHex[data[i] >> 4];
        out[i * 2 + 1] = kHex[data[i] & 0xF];
    }
    return out;
}

uint64_t now_ms() {
    return static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count());
}

class TcpCore final : public Core {
public:
    ~TcpCore() override { stop(); }

    bool start(const CoreConfig& config, std::string* error) override {
        stop();
        config_ = config;
        if (config_.port <= 0 || config_.port > 65535) {
            if (error) *error = "invalid TCP port";
            return false;
        }
        fps_ = std::clamp(config_.fps, 1, 240);
        stop_.store(false, std::memory_order_release);
        running_.store(true, std::memory_order_release);
        worker_ = std::thread(&TcpCore::run, this);
        if (error) error->clear();
        return true;
    }

    void stop() override {
        stop_.store(true, std::memory_order_release);
        wake_.notify_all();
        {
            std::lock_guard<std::mutex> lock(socket_mutex_);
            if (fd_ != kInvalidSocket) {
#if defined(_WIN32)
                shutdown(fd_, SD_BOTH);
#else
                shutdown(fd_, SHUT_RDWR);
#endif
            }
        }
        if (worker_.joinable()) worker_.join();
        running_.store(false, std::memory_order_release);
        close_socket();
    }

    void set_input(const InputState& input) override {
        std::lock_guard<std::mutex> lock(input_mutex_);
        input_ = input;
    }

    FramePtr latest_frame(Screen screen) override {
        std::lock_guard<std::mutex> lock(frame_mutex_);
        return screen == Screen::Top ? top_ : bottom_;
    }

    void poll_events(CoreEvents* events) override {
        if (!events) return;
        std::lock_guard<std::mutex> lock(event_mutex_);
        events->coverage.insert(events->coverage.end(), pending_coverage_.begin(),
                                pending_coverage_.end());
        events->dispatch_misses.insert(events->dispatch_misses.end(),
                                       pending_misses_.begin(),
                                       pending_misses_.end());
        pending_coverage_.clear();
        pending_misses_.clear();
    }

    CoreStatus status() const override {
        std::lock_guard<std::mutex> lock(status_mutex_);
        return status_;
    }

    const char* name() const override { return "tcp"; }

private:
    void run() {
        int backoff_ms = 500;
        while (!stop_.load(std::memory_order_acquire)) {
            if (!connect_socket()) {
                set_status(false, "waiting for ndsrecomp debug server at " +
                                      config_.host + ":" +
                                      std::to_string(config_.port));
                std::unique_lock<std::mutex> lock(wake_mutex_);
                wake_.wait_for(lock, std::chrono::milliseconds(backoff_ms),
                               [this] { return stop_.load(); });
                backoff_ms = std::min(backoff_ms * 2, 5000);
                continue;
            }
            backoff_ms = 500;
            {
                std::lock_guard<std::mutex> lock(miss_mutex_);
                seen_misses_.clear();
            }
            {
                std::lock_guard<std::mutex> lock(coverage_mutex_);
                known_coverage_.clear();
            }
            dispatch_offset_ = 0;
            dispatch_seen_size_ = 0;
            if (!ping()) {
                close_socket();
                continue;
            }
            set_status(true, "attached to ndsrecomp debug server");
            if (config_.drive_frames) {
                uint64_t vblank = 0;
                if (event_counts(&vblank)) target_vblank_ = vblank;
            }
            auto next = std::chrono::steady_clock::now();
            const auto step = std::chrono::microseconds(1000000 / fps_);
            auto last_coverage = std::chrono::steady_clock::now() - 5s;
            auto last_log = std::chrono::steady_clock::now() - 5s;
            auto last_fps = std::chrono::steady_clock::now();
            uint64_t frames = 0;
            uint64_t fps_frames = 0;
            bool alive = true;
            while (!stop_.load(std::memory_order_acquire) && alive) {
                send_input_if_changed();

                if (config_.drive_frames) {
                    ++target_vblank_;
                    std::string request =
                        "{\"cmd\":\"run_to_event\",\"event\":\"vblank9\","
                        "\"count\":" + std::to_string(target_vblank_) + "}";
                    std::string reply;
                    if (!request_line(request, &reply)) { alive = false; break; }
                    if (reply.find("\"error\"") != std::string::npos) {
                        alive = false;
                        break;
                    }
                }

                auto top = std::make_shared<Frame>();
                if (!fetch_frame(9, top.get())) { alive = false; break; }
                ++frames;
                ++fps_frames;
                {
                    std::lock_guard<std::mutex> lock(frame_mutex_);
                    top_ = top;
                }
                if ((frames & 1u) == 0u) {
                    auto bottom = std::make_shared<Frame>();
                    if (!fetch_frame(7, bottom.get())) { alive = false; break; }
                    std::lock_guard<std::mutex> lock(frame_mutex_);
                    bottom_ = bottom;
                }
                {
                    std::lock_guard<std::mutex> lock(status_mutex_);
                    status_.frames = frames;
                    status_.fps = fps_value_;
                }

                const auto now = std::chrono::steady_clock::now();
                if (now - last_coverage >= 2s) {
                    poll_coverage();
                    last_coverage = now;
                }
                if (now - last_log >= 1s) {
                    poll_dispatch_log();
                    last_log = now;
                }
                if (now - last_fps >= 1s) {
                    fps_value_ = static_cast<double>(fps_frames) /
                                 std::chrono::duration<double>(now - last_fps).count();
                    fps_frames = 0;
                    last_fps = now;
                }
                next += step;
                std::unique_lock<std::mutex> lock(wake_mutex_);
                wake_.wait_until(lock, next, [this] { return stop_.load(); });
                if (std::chrono::steady_clock::now() > next + step * 2) {
                    next = std::chrono::steady_clock::now();
                }
            }
            close_socket();
            set_status(false, "debug server disconnected");
            if (!stop_.load()) {
                std::unique_lock<std::mutex> lock(wake_mutex_);
                wake_.wait_for(lock, 750ms, [this] { return stop_.load(); });
            }
        }
    }

    void set_status(bool connected, std::string detail) {
        std::lock_guard<std::mutex> lock(status_mutex_);
        status_.connected = connected;
        status_.running = running_.load();
        status_.driving = config_.drive_frames;
        status_.detail = std::move(detail);
    }

    bool connect_socket() {
        close_socket();
#if defined(_WIN32)
        WSADATA wsa{};
        WSAStartup(MAKEWORD(2, 2), &wsa);
#endif
        addrinfo hints{};
        hints.ai_family = AF_UNSPEC;
        hints.ai_socktype = SOCK_STREAM;
        addrinfo* result = nullptr;
        const std::string port = std::to_string(config_.port);
        if (getaddrinfo(config_.host.c_str(), port.c_str(), &hints, &result) != 0) {
            return false;
        }
        Socket fd = kInvalidSocket;
        for (addrinfo* it = result; it; it = it->ai_next) {
            fd = socket(it->ai_family, it->ai_socktype, it->ai_protocol);
            if (fd == kInvalidSocket) continue;
            timeval tv{};
            tv.tv_sec = 10;
            tv.tv_usec = 0;
            setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO,
                       reinterpret_cast<const char*>(&tv), sizeof(tv));
            setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO,
                       reinterpret_cast<const char*>(&tv), sizeof(tv));
            int one = 1;
            setsockopt(fd, IPPROTO_TCP, TCP_NODELAY,
                       reinterpret_cast<const char*>(&one), sizeof(one));
            if (connect(fd, it->ai_addr, static_cast<int>(it->ai_addrlen)) == 0) {
                break;
            }
#if defined(_WIN32)
            closesocket(fd);
#else
            close(fd);
#endif
            fd = kInvalidSocket;
        }
        freeaddrinfo(result);
        if (fd == kInvalidSocket) return false;
        {
            std::lock_guard<std::mutex> lock(socket_mutex_);
            fd_ = fd;
            read_buffer_.clear();
        }
        return true;
    }

    void close_socket() {
        std::lock_guard<std::mutex> lock(socket_mutex_);
        if (fd_ != kInvalidSocket) {
#if defined(_WIN32)
            closesocket(fd_);
#else
            close(fd_);
#endif
            fd_ = kInvalidSocket;
        }
        read_buffer_.clear();
    }

    bool send_all(const std::string& data) {
        std::lock_guard<std::mutex> lock(socket_mutex_);
        if (fd_ == kInvalidSocket) return false;
        size_t sent = 0;
        while (sent < data.size()) {
#if defined(_WIN32)
            const int n = send(fd_, data.data() + sent,
                               static_cast<int>(data.size() - sent), 0);
#else
            const ssize_t n = send(fd_, data.data() + sent, data.size() - sent,
                                   MSG_NOSIGNAL);
#endif
            if (n <= 0) return false;
            sent += static_cast<size_t>(n);
        }
        return true;
    }

    bool recv_line(std::string* line) {
        std::lock_guard<std::mutex> lock(socket_mutex_);
        if (fd_ == kInvalidSocket) return false;
        for (;;) {
            const size_t newline = read_buffer_.find('\n');
            if (newline != std::string::npos) {
                *line = read_buffer_.substr(0, newline);
                read_buffer_.erase(0, newline + 1);
                if (!line->empty() && line->back() == '\r') line->pop_back();
                return true;
            }
            std::array<char, 65536> buffer{};
#if defined(_WIN32)
            const int n = recv(fd_, buffer.data(),
                               static_cast<int>(buffer.size()), 0);
#else
            const ssize_t n = recv(fd_, buffer.data(), buffer.size(), 0);
#endif
            if (n <= 0) return false;
            read_buffer_.append(buffer.data(), static_cast<size_t>(n));
            if (read_buffer_.size() > 64u * 1024u * 1024u) return false;
        }
    }

    bool request_line(const std::string& request, std::string* reply) {
        if (!send_all(request + "\n")) return false;
        return recv_line(reply);
    }

    bool ping() {
        std::string reply;
        if (!request_line("{\"cmd\":\"ping\"}", &reply)) return false;
        return reply.find("\"pong\":true") != std::string::npos;
    }

    bool event_counts(uint64_t* vblank9) {
        std::string reply;
        if (!request_line("{\"cmd\":\"event_counts\"}", &reply)) return false;
        if (vblank9) get_u64(reply, "vblank9", vblank9);
        return true;
    }

    bool fetch_frame(int cpu, Frame* frame) {
        std::string reply;
        const std::string command =
            std::string("{\"cmd\":\"framebuffer\",\"engine\":\"") +
            (cpu == 9 ? "A" : "B") + "\"}";
        if (!request_line(command, &reply)) return false;
        if (reply.find("\"error\"") != std::string::npos) return false;
        uint64_t w = 0;
        uint64_t h = 0;
        get_u64(reply, "w", &w);
        get_u64(reply, "h", &h);
        std::string rgb;
        if (!get_string(reply, "rgb", &rgb)) return false;
        std::vector<uint8_t> bytes;
        if (!decode_hex(rgb, &bytes)) return false;
        if (w == 0 || h == 0) return false;
        const size_t pixels = static_cast<size_t>(w) * static_cast<size_t>(h);
        if (bytes.size() < pixels * 3u) return false;
        // The host screen is fixed at 256x192; centre-crop/pad defensively.
        for (int y = 0; y < kScreenH; ++y) {
            for (int x = 0; x < kScreenW; ++x) {
                size_t src = 0;
                if (static_cast<uint64_t>(x) < w && static_cast<uint64_t>(y) < h) {
                    src = (static_cast<size_t>(y) * static_cast<size_t>(w) +
                           static_cast<size_t>(x)) * 3u;
                } else {
                    src = 0;
                }
                const size_t dst =
                    (static_cast<size_t>(y) * kScreenW + static_cast<size_t>(x)) * 4u;
                frame->rgba[dst + 0] = bytes[src + 0];
                frame->rgba[dst + 1] = bytes[src + 1];
                frame->rgba[dst + 2] = bytes[src + 2];
                frame->rgba[dst + 3] = 255;
            }
        }
        static std::atomic<uint64_t> sequence{1};
        frame->sequence = sequence.fetch_add(1, std::memory_order_relaxed);
        return true;
    }

    bool read_guest_bytes(int cpu, uint32_t address, size_t length,
                          std::vector<uint8_t>* out) {
        std::string reply;
        const std::string command =
            "{\"cmd\":\"read_mem\",\"cpu\":" + std::to_string(cpu == 7 ? 7 : 9) +
            ",\"addr\":" + std::to_string(address) +
            ",\"len\":" + std::to_string(length) + "}";
        if (!request_line(command, &reply)) return false;
        std::string hex;
        if (!get_string(reply, "hex", &hex)) return false;
        return decode_hex(hex, out);
    }

    void poll_coverage() {
        std::string reply;
        if (!request_line("{\"cmd\":\"tier3_coverage\",\"max\":1536}", &reply)) {
            return;
        }
        std::vector<std::string> objects;
        if (!jsonlite::array_objects(reply, "entries", &objects)) return;
        std::lock_guard<std::mutex> coverage_lock(coverage_mutex_);
        std::lock_guard<std::mutex> event_lock(event_mutex_);
        for (const std::string& object : objects) {
            uint64_t cpu = 9;
            uint64_t pc = 0;
            uint64_t caller = 0;
            uint64_t thumb = 0;
            uint64_t kind = 0;
            uint64_t hits = 0;
            get_u64(object, "cpu", &cpu);
            get_u64(object, "pc", &pc);
            get_u64(object, "caller", &caller);
            get_u64(object, "thumb", &thumb);
            get_u64(object, "kind", &kind);
            get_u64(object, "hits", &hits);
            const std::string key = std::to_string(cpu) + ":" +
                                    std::to_string(pc) + ":" +
                                    std::to_string(thumb) + ":" +
                                    std::to_string(kind);
            if (!known_coverage_.insert(key).second) continue;
            CoverageEntry entry;
            entry.cpu = cpu == 7 ? 7 : 9;
            entry.pc = static_cast<uint32_t>(pc);
            entry.caller = static_cast<uint32_t>(caller);
            entry.thumb = thumb != 0;
            entry.kind = static_cast<uint8_t>(kind);
            entry.hits = hits;
            std::vector<uint8_t> bytes;
            if (read_guest_bytes(entry.cpu, entry.pc, entry.bytes.size(), &bytes)) {
                const size_t n = std::min(bytes.size(), entry.bytes.size());
                std::copy_n(bytes.begin(), n, entry.bytes.begin());
                entry.bytes_len = n;
            }
            pending_coverage_.push_back(entry);
        }
        {
            std::lock_guard<std::mutex> lock(status_mutex_);
            status_.coverage_entries = known_coverage_.size();
        }
    }

    void poll_dispatch_log() {
        if (config_.dispatch_log.empty()) return;
        std::ifstream file(config_.dispatch_log, std::ios::binary);
        if (!file) return;
        file.seekg(0, std::ios::end);
        const std::streamoff size = file.tellg();
        if (size < 0) return;
        if (dispatch_seen_size_ == 0 || size < static_cast<std::streamoff>(dispatch_offset_)) {
            // Attach from the current end on first sight: old runs are already
            // represented by the persisted records.
            if (dispatch_seen_size_ == 0) {
                dispatch_offset_ = static_cast<uint64_t>(size);
                dispatch_seen_size_ = static_cast<uint64_t>(size);
                return;
            }
            dispatch_offset_ = 0;
        }
        if (static_cast<std::streamoff>(dispatch_offset_) >= size) return;
        file.seekg(static_cast<std::streamoff>(dispatch_offset_));
        std::string data;
        data.resize(static_cast<size_t>(size - static_cast<std::streamoff>(dispatch_offset_)));
        file.read(data.data(), static_cast<std::streamsize>(data.size()));
        const size_t got = static_cast<size_t>(file.gcount());
        data.resize(got);
        dispatch_offset_ += got;
        dispatch_seen_size_ = static_cast<uint64_t>(size);

        std::lock_guard<std::mutex> event_lock(event_mutex_);
        std::lock_guard<std::mutex> miss_lock(miss_mutex_);
        int cpu = 9;
        bool in_block = false;
        uint32_t address = 0;
        bool thumb = false;
        std::string raw;
        auto flush = [&]() {
            if (!in_block) return;
            const std::string key = std::to_string(cpu) + ":" +
                                    std::to_string(address) + ":" +
                                    std::to_string(thumb ? 1 : 0);
            if (seen_misses_.insert(key).second) {
                DispatchMiss miss;
                miss.cpu = cpu;
                miss.pc = address;
                miss.thumb = thumb;
                miss.raw = raw;
                pending_misses_.push_back(std::move(miss));
            }
            in_block = false;
            address = 0;
            thumb = false;
            raw.clear();
        };
        size_t start = 0;
        while (start <= data.size()) {
            const size_t end = data.find('\n', start);
            const std::string line =
                data.substr(start, end == std::string::npos ? std::string::npos
                                                            : end - start);
            if (line.rfind("# cpu=arm9", 0) == 0) cpu = 9;
            else if (line.rfind("# cpu=arm7", 0) == 0) cpu = 7;
            if (line.rfind("[[entry_point]]", 0) == 0) {
                flush();
                in_block = true;
                raw = line + "\n";
            } else if (in_block) {
                if (line.empty()) {
                    flush();
                } else {
                    raw += line + "\n";
                    const size_t addr_pos = line.find("addr = 0x");
                    if (addr_pos != std::string::npos) {
                        address = static_cast<uint32_t>(
                            std::strtoul(line.c_str() + addr_pos + 9, nullptr, 16));
                    }
                    if (line.find("mode = \"thumb\"") != std::string::npos) {
                        thumb = true;
                    } else if (line.find("mode = \"arm\"") != std::string::npos) {
                        thumb = false;
                    }
                }
            }
            if (end == std::string::npos) break;
            start = end + 1;
        }
        flush();
        {
            std::lock_guard<std::mutex> lock(status_mutex_);
            status_.dispatch_misses = seen_misses_.size();
        }
    }

    void send_input_if_changed() {
        InputState input;
        {
            std::lock_guard<std::mutex> lock(input_mutex_);
            input = input_;
        }
        std::string reply;
        if (input.keys != last_input_.keys) {
            if (!request_line("{\"cmd\":\"keys\",\"mask\":" +
                                  std::to_string(input.keys) + "}", &reply)) {
                return;
            }
            last_input_.keys = input.keys;
        }
        if (input.touch_down != last_input_.touch_down ||
            (input.touch_down &&
             (input.touch_x != last_input_.touch_x ||
              input.touch_y != last_input_.touch_y))) {
            if (!request_line("{\"cmd\":\"touch\",\"x\":" +
                                  std::to_string(input.touch_x) + ",\"y\":" +
                                  std::to_string(input.touch_y) + ",\"down\":" +
                                  (input.touch_down ? "1" : "0") + "}", &reply)) {
                return;
            }
            last_input_.touch_down = input.touch_down;
            last_input_.touch_x = input.touch_x;
            last_input_.touch_y = input.touch_y;
        }
    }

    CoreConfig config_{};
    std::atomic<bool> running_{false};
    std::atomic<bool> stop_{false};
    std::thread worker_;
    mutable std::mutex wake_mutex_;
    std::condition_variable wake_;

    mutable std::mutex socket_mutex_;
    Socket fd_ = kInvalidSocket;
    std::string read_buffer_;

    mutable std::mutex frame_mutex_;
    FramePtr top_;
    FramePtr bottom_;

    mutable std::mutex input_mutex_;
    InputState input_{};
    InputState last_input_{};

    mutable std::mutex status_mutex_;
    CoreStatus status_{};
    double fps_value_ = 0.0;

    mutable std::mutex event_mutex_;
    std::vector<CoverageEntry> pending_coverage_;
    std::vector<DispatchMiss> pending_misses_;
    std::mutex coverage_mutex_;
    std::unordered_set<std::string> known_coverage_;
    std::mutex miss_mutex_;
    std::unordered_set<std::string> seen_misses_;

    uint64_t target_vblank_ = 0;
    uint64_t dispatch_offset_ = 0;
    uint64_t dispatch_seen_size_ = 0;
    int fps_ = 60;
};

}  // namespace

std::unique_ptr<Core> make_tcp_core() {
    return std::make_unique<TcpCore>();
}

}  // namespace moon
