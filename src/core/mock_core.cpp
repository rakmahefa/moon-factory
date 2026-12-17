#include "moon/core.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <memory>
#include <mutex>
#include <thread>

namespace moon {
namespace {

using namespace std::chrono_literals;

void put_px(Frame* frame, int x, int y, uint8_t r, uint8_t g, uint8_t b) {
    if (x < 0 || y < 0 || x >= kScreenW || y >= kScreenH) return;
    const size_t i = (static_cast<size_t>(y) * kScreenW + x) * 4;
    frame->rgba[i + 0] = r;
    frame->rgba[i + 1] = g;
    frame->rgba[i + 2] = b;
    frame->rgba[i + 3] = 255;
}

void blend_px(Frame* frame, int x, int y, uint8_t r, uint8_t g, uint8_t b,
              uint8_t a) {
    if (x < 0 || y < 0 || x >= kScreenW || y >= kScreenH) return;
    const size_t i = (static_cast<size_t>(y) * kScreenW + x) * 4;
    const int inv = 255 - a;
    frame->rgba[i + 0] = static_cast<uint8_t>((frame->rgba[i + 0] * inv + r * a) / 255);
    frame->rgba[i + 1] = static_cast<uint8_t>((frame->rgba[i + 1] * inv + g * a) / 255);
    frame->rgba[i + 2] = static_cast<uint8_t>((frame->rgba[i + 2] * inv + b * a) / 255);
    frame->rgba[i + 3] = 255;
}

void fill_rect(Frame* frame, int x, int y, int w, int h, uint8_t r,
               uint8_t g, uint8_t b) {
    for (int yy = y; yy < y + h; ++yy)
        for (int xx = x; xx < x + w; ++xx) put_px(frame, xx, yy, r, g, b);
}

void circle(Frame* frame, float cx, float cy, float radius, uint8_t r,
            uint8_t g, uint8_t b, bool filled = true) {
    const int x0 = static_cast<int>(std::floor(cx - radius));
    const int x1 = static_cast<int>(std::ceil(cx + radius));
    const int y0 = static_cast<int>(std::floor(cy - radius));
    const int y1 = static_cast<int>(std::ceil(cy + radius));
    for (int y = y0; y <= y1; ++y) {
        for (int x = x0; x <= x1; ++x) {
            const float dx = (x + 0.5f) - cx;
            const float dy = (y + 0.5f) - cy;
            const float d2 = dx * dx + dy * dy;
            if (d2 <= radius * radius) {
                if (filled) {
                    put_px(frame, x, y, r, g, b);
                } else if (d2 >= (radius - 1.0f) * (radius - 1.0f)) {
                    put_px(frame, x, y, r, g, b);
                }
            }
        }
    }
}

class MockCore final : public Core {
public:
    ~MockCore() override { stop(); }

    bool start(const CoreConfig& config, std::string* error) override {
        stop();
        config_ = config;
        fps_ = std::clamp(config.fps, 1, 240);
        if (error) error->clear();
        running_.store(true, std::memory_order_release);
        stop_.store(false, std::memory_order_release);
        {
            auto top = std::make_shared<Frame>();
            auto bottom = std::make_shared<Frame>();
            render(*top, *bottom, 0);
            std::lock_guard<std::mutex> lock(frame_mutex_);
            top_ = std::move(top);
            bottom_ = std::move(bottom);
            top_seq_ = bottom_seq_ = 1;
        }
        worker_ = std::thread(&MockCore::run, this);
        return true;
    }

    void stop() override {
        stop_.store(true, std::memory_order_release);
        wake_.notify_all();
        if (worker_.joinable()) worker_.join();
        running_.store(false, std::memory_order_release);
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
                                       pending_misses_.begin(), pending_misses_.end());
        pending_coverage_.clear();
        pending_misses_.clear();
    }

    CoreStatus status() const override {
        std::lock_guard<std::mutex> lock(status_mutex_);
        return status_;
    }

    const char* name() const override { return "mock"; }

private:
    void run() {
        using clock = std::chrono::steady_clock;
        auto next = clock::now();
        const auto step = std::chrono::microseconds(1000000 / fps_);
        uint64_t tick = 1;
        while (!stop_.load(std::memory_order_acquire)) {
            auto top = std::make_shared<Frame>();
            auto bottom = std::make_shared<Frame>();
            InputState input;
            {
                std::lock_guard<std::mutex> lock(input_mutex_);
                input = input_;
            }
            render(*top, *bottom, tick, input);
            {
                std::lock_guard<std::mutex> lock(frame_mutex_);
                top_ = std::move(top);
                bottom_ = std::move(bottom);
                top_seq_ = bottom_seq_ = tick + 1;
            }
            {
                std::lock_guard<std::mutex> lock(status_mutex_);
                status_.connected = true;
                status_.running = true;
                status_.detail = "demo pattern";
                status_.frames = tick;
                status_.vblanks = tick;
            }
            ++tick;
            next += step;
            std::unique_lock<std::mutex> lock(wake_mutex_);
            wake_.wait_until(lock, next, [this] {
                return stop_.load(std::memory_order_acquire);
            });
        }
    }

    void render(Frame& top, Frame& bottom, uint64_t tick,
                const InputState& input = {}) {
        const float t = static_cast<float>(tick % 600) / 600.0f;
        // Top: deep indigo sky, drifting moon, stars, colour bars.
        for (int y = 0; y < kScreenH; ++y) {
            const float v = static_cast<float>(y) / (kScreenH - 1);
            const uint8_t r = static_cast<uint8_t>(10 + 16 * v);
            const uint8_t g = static_cast<uint8_t>(12 + 10 * v);
            const uint8_t b = static_cast<uint8_t>(32 + 48 * v);
            for (int x = 0; x < kScreenW; ++x) put_px(&top, x, y, r, g, b);
        }
        for (int i = 0; i < 48; ++i) {
            const int x = (i * 73 + 19) % kScreenW;
            const int y = (i * 37 + 11) % 120;
            const uint8_t s = static_cast<uint8_t>(80 + (i * 29) % 160);
            put_px(&top, x, y, s, s, static_cast<uint8_t>(s + 20));
        }
        const float moon_x = 64.0f + 128.0f * (0.5f + 0.5f * std::sin(t * 6.28318f));
        const float moon_y = 72.0f + 18.0f * std::sin(t * 12.566f);
        circle(&top, moon_x, moon_y, 26.0f, 238, 232, 205);
        circle(&top, moon_x + 8.0f, moon_y - 6.0f, 5.0f, 210, 202, 178);
        circle(&top, moon_x - 7.0f, moon_y + 9.0f, 3.0f, 210, 202, 178);
        circle(&top, moon_x + 2.0f, moon_y + 14.0f, 4.0f, 210, 202, 178);
        // Ground + scrolling grid.
        fill_rect(&top, 0, 148, kScreenW, 44, 16, 12, 28);
        for (int x = 0; x < kScreenW; x += 16) {
            const int offset = static_cast<int>((tick * 2) % 16);
            for (int y = 148; y < kScreenH; y += 8) {
                put_px(&top, (x + offset) % kScreenW, y, 44, 34, 72);
            }
        }
        for (int x = 0; x < kScreenW; x += 32) {
            const int offset = static_cast<int>((tick * 3) % 32);
            for (int y = 148; y < kScreenH; ++y) {
                put_px(&top, (x + offset) % kScreenW, y, 40, 30, 66);
            }
        }
        // Colour bars along the very bottom.
        static const uint8_t bars[6][3] = {
            {235, 64, 92}, {245, 150, 55}, {240, 220, 80},
            {80, 200, 120}, {64, 160, 230}, {150, 90, 220}};
        for (int i = 0; i < 6; ++i) {
            fill_rect(&top, i * (kScreenW / 6), 184, kScreenW / 6, 8,
                      bars[i][0], bars[i][1], bars[i][2]);
        }

        // Bottom: stylus canvas with a grid and touch crosshair.
        for (int y = 0; y < kScreenH; ++y) {
            const float v = static_cast<float>(y) / (kScreenH - 1);
            const uint8_t r = static_cast<uint8_t>(6 + 10 * v);
            const uint8_t g = static_cast<uint8_t>(20 + 22 * v);
            const uint8_t b = static_cast<uint8_t>(26 + 18 * v);
            for (int x = 0; x < kScreenW; ++x) put_px(&bottom, x, y, r, g, b);
        }
        for (int x = 0; x < kScreenW; x += 16) {
            for (int y = 0; y < kScreenH; y += 16) {
                put_px(&bottom, x, y, 26, 58, 64);
            }
        }
        fill_rect(&bottom, 8, 8, 240, 1, 40, 100, 108);
        fill_rect(&bottom, 8, 182, 240, 1, 40, 100, 108);
        if (input.touch_down) {
            circle(&bottom, static_cast<float>(input.touch_x),
                   static_cast<float>(input.touch_y), 12.0f, 90, 230, 220);
            circle(&bottom, static_cast<float>(input.touch_x),
                   static_cast<float>(input.touch_y), 20.0f, 40, 120, 130, false);
        }
    }

    CoreConfig config_{};
    std::atomic<bool> running_{false};
    std::atomic<bool> stop_{false};
    std::thread worker_;
    std::mutex wake_mutex_;
    std::condition_variable wake_;
    int fps_ = 60;

    mutable std::mutex frame_mutex_;
    FramePtr top_;
    FramePtr bottom_;
    uint64_t top_seq_ = 0;
    uint64_t bottom_seq_ = 0;

    std::mutex input_mutex_;
    InputState input_{};

    mutable std::mutex status_mutex_;
    CoreStatus status_{};

    std::mutex event_mutex_;
    std::vector<CoverageEntry> pending_coverage_;
    std::vector<DispatchMiss> pending_misses_;
};

}  // namespace

std::unique_ptr<Core> make_mock_core() {
    return std::make_unique<MockCore>();
}

}  // namespace moon
