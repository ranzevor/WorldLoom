#pragma once

#include <worldloom/core/common_schema.hpp>
#include <worldloom/core/error_codes.hpp>
#include <worldloom/core/json.hpp>
#include <worldloom/core/types.hpp>
#include <worldloom/core/value.hpp>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

namespace worldloom::package {

inline constexpr uint32_t kMaxWorkerFrameBytes = 16u * 1024u * 1024u;

struct SubprocessRunOptions {
    std::string executable{};
    std::vector<std::string> args{};
    std::string working_directory{};
    std::string stdin_bytes{};
    uint64_t timeout_ms{30000ULL};
    size_t max_output_bytes{4u * 1024u * 1024u};
};

struct SubprocessRunResult {
    bool launched{false};
    bool timed_out{false};
    int exit_code{-1};
    uint64_t pid{0};
    std::string stdout_text{};
    std::string stderr_text{};
    std::string launch_error{};
};

namespace worker_ipc_detail {

#if defined(_WIN32)
[[nodiscard]] std::wstring Utf8ToWide(std::string_view s);
#endif

} // namespace worker_ipc_detail

// Executes an arbitrary OS subprocess with non-blocking stdout/stderr pipe capture and hard timeout kill.
[[nodiscard]] SubprocessRunResult RunSubprocessWithTimeout(const SubprocessRunOptions& opts);

// Persistent out-of-process worker session speaking length-prefixed WLW1 frames over OS pipes.
class ProcessWorkerSandboxHost {
public:
    ProcessWorkerSandboxHost() = default;
    ~ProcessWorkerSandboxHost();

    ProcessWorkerSandboxHost(const ProcessWorkerSandboxHost&) = delete;
    ProcessWorkerSandboxHost& operator=(const ProcessWorkerSandboxHost&) = delete;

    ProcessWorkerSandboxHost(ProcessWorkerSandboxHost&& other) noexcept;
    ProcessWorkerSandboxHost& operator=(ProcessWorkerSandboxHost&& other) noexcept;

    [[nodiscard]] bool Start(
        std::string_view executable,
        const std::vector<std::string>& args,
        std::string_view working_directory = "",
        std::string* out_error = nullptr
    );

    [[nodiscard]] bool IsRunning() const noexcept;

    [[nodiscard]] bool SendRequestWithTimeout(
        const core::Value& request,
        core::Value& out_response,
        uint64_t timeout_ms = 2000ULL,
        std::string* out_error = nullptr
    );

    void Stop(uint64_t grace_ms = 200ULL) noexcept;

    [[nodiscard]] uint64_t WorkerPid() const noexcept { return worker_pid_; }
    [[nodiscard]] bool ExitedUnexpectedly() const noexcept { return exited_unexpectedly_; }
    [[nodiscard]] bool TimedOut() const noexcept { return timed_out_; }
    [[nodiscard]] int LastExitCode() const noexcept { return last_exit_code_; }

private:
    void MarkDeadAndReap() noexcept;
    void KillAndReap() noexcept;
    [[nodiscard]] bool ReadExactWithDeadline(
        void* dst,
        size_t len,
        std::chrono::steady_clock::time_point deadline
    ) noexcept;

#if defined(_WIN32)
    static constexpr std::uintptr_t kInvalidNative = ~std::uintptr_t{0};
    std::uintptr_t h_process_{kInvalidNative};
    std::uintptr_t h_write_stdin_{kInvalidNative};
    std::uintptr_t h_read_stdout_{kInvalidNative};
#else
    int pid_{-1};
    int write_stdin_fd_{-1};
    int read_stdout_fd_{-1};
#endif

    uint64_t worker_pid_{0};
    bool exited_unexpectedly_{false};
    bool timed_out_{false};
    int last_exit_code_{0};
};

// Worker-side binary WLW1 request loop reading stdin and writing stdout over raw OS binary handles.
using WorkerRequestHandler = std::function<bool(const core::Value& req, core::Value& resp)>;

int RunWorkerProcessLoop(WorkerRequestHandler handler);

} // namespace worldloom::package
