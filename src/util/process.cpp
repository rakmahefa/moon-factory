#include "util/process.h"

#include <array>
#include <cerrno>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <string>

#if defined(_WIN32)
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

namespace moon {

std::string shell_quote(const std::string& value) {
#if defined(_WIN32)
    std::string out = "\"";
    for (char c : value) {
        if (c == '"') out += "\\\"";
        else out.push_back(c);
    }
    out += "\"";
    return out;
#else
    std::string out = "'";
    for (char c : value) {
        if (c == '\'') out += "'\\''";
        else out.push_back(c);
    }
    out += "'";
    return out;
#endif
}

ProcessJob::~ProcessJob() { stop_and_join(); }

void ProcessJob::stop_and_join() {
    if (worker_.joinable()) worker_.join();
}

bool ProcessJob::start(const std::string& command,
                       const std::string& working_dir) {
    if (running_.load(std::memory_order_acquire)) return false;
    stop_and_join();
    {
        std::lock_guard<std::mutex> lock(mutex_);
        output_.clear();
    }
    exit_code_.store(-1, std::memory_order_release);
    finished_.store(false, std::memory_order_release);
    running_.store(true, std::memory_order_release);
    try {
        worker_ = std::thread(&ProcessJob::run, this, command, working_dir);
    } catch (...) {
        running_.store(false, std::memory_order_release);
        finished_.store(true, std::memory_order_release);
        return false;
    }
    return true;
}

void ProcessJob::run(std::string command, std::string working_dir) {
#if defined(_WIN32)
    std::string full;
    if (!working_dir.empty()) {
        full = "cd /d " + shell_quote(working_dir) + " && ";
    }
    full += command + " 2>&1";
    FILE* pipe = _popen(full.c_str(), "rb");
    if (!pipe) {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            output_ = "failed to start process\n";
        }
        exit_code_.store(-1, std::memory_order_release);
        running_.store(false, std::memory_order_release);
        finished_.store(true, std::memory_order_release);
        return;
    }
    std::array<char, 4096> buffer{};
    std::size_t n = 0;
    while ((n = std::fread(buffer.data(), 1, buffer.size(), pipe)) > 0) {
        std::lock_guard<std::mutex> lock(mutex_);
        output_.append(buffer.data(), n);
    }
    const int rc = _pclose(pipe);
    exit_code_.store(rc);
#else
    int fds[2];
    if (pipe(fds) != 0) {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            output_ = std::string("pipe() failed: ") + std::strerror(errno) + "\n";
        }
        running_.store(false, std::memory_order_release);
        finished_.store(true, std::memory_order_release);
        return;
    }
    const pid_t pid = fork();
    if (pid < 0) {
        close(fds[0]);
        close(fds[1]);
        std::lock_guard<std::mutex> lock(mutex_);
        output_ = std::string("fork() failed: ") + std::strerror(errno) + "\n";
        running_.store(false, std::memory_order_release);
        finished_.store(true, std::memory_order_release);
        return;
    }
    if (pid == 0) {
        // Child: stdout+stderr into the pipe, then exec the shell.
        dup2(fds[1], STDOUT_FILENO);
        dup2(fds[1], STDERR_FILENO);
        close(fds[0]);
        close(fds[1]);
        if (!working_dir.empty()) {
            if (chdir(working_dir.c_str()) != 0) {
                std::fprintf(stderr, "chdir(%s) failed: %s\n",
                             working_dir.c_str(), std::strerror(errno));
                _exit(127);
            }
        }
        execl("/bin/sh", "sh", "-c", command.c_str(), static_cast<char*>(nullptr));
        std::fprintf(stderr, "exec(/bin/sh) failed: %s\n", std::strerror(errno));
        _exit(127);
    }
    close(fds[1]);
    std::array<char, 4096> buffer{};
    for (;;) {
        const ssize_t n = read(fds[0], buffer.data(), buffer.size());
        if (n > 0) {
            std::lock_guard<std::mutex> lock(mutex_);
            output_.append(buffer.data(), static_cast<std::size_t>(n));
        } else if (n == 0) {
            break;
        } else if (errno != EINTR) {
            break;
        }
    }
    close(fds[0]);
    int status = 0;
    while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {
    }
    if (WIFEXITED(status)) exit_code_.store(WEXITSTATUS(status));
    else if (WIFSIGNALED(status)) exit_code_.store(128 + WTERMSIG(status));
    else exit_code_.store(-1);
#endif
    running_.store(false, std::memory_order_release);
    finished_.store(true, std::memory_order_release);
}

std::string ProcessJob::output() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return output_;
}

void ProcessJob::clear() {
    std::lock_guard<std::mutex> lock(mutex_);
    output_.clear();
}

}  // namespace moon
