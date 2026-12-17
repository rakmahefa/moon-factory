// process.h — tiny async subprocess helper for the heal/hook codegen buttons.
#pragma once

#include <atomic>
#include <mutex>
#include <string>
#include <thread>

namespace moon {

class ProcessJob {
public:
    ProcessJob() = default;
    ~ProcessJob();
    ProcessJob(const ProcessJob&) = delete;
    ProcessJob& operator=(const ProcessJob&) = delete;

    // Starts `command` via /bin/sh (or cmd.exe on Windows). The job owns the
    // child and can be polled from the UI thread. Returns false if the process
    // could not be started. A second start() while running returns false.
    bool start(const std::string& command, const std::string& working_dir);
    bool running() const { return running_.load(std::memory_order_acquire); }
    bool finished() const { return finished_.load(std::memory_order_acquire); }
    int exit_code() const { return exit_code_.load(std::memory_order_acquire); }

    std::string output() const;
    void clear();

private:
    void run(std::string command, std::string working_dir);
    void stop_and_join();

    std::atomic<bool> running_{false};
    std::atomic<bool> finished_{false};
    std::atomic<int> exit_code_{-1};
    mutable std::mutex mutex_;
    std::string output_;
    std::thread worker_;
};

std::string shell_quote(const std::string& value);

}  // namespace moon
