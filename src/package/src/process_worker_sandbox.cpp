#include <worldloom/package/process_worker_sandbox.hpp>
#include <worldloom/package/extension_toolchain.hpp>
#include <worldloom/package/world_package_install_session.hpp>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <utility>

#if defined(_WIN32)
    #ifndef WIN32_LEAN_AND_MEAN
        #define WIN32_LEAN_AND_MEAN
    #endif
    #ifndef NOMINMAX
        #define NOMINMAX
    #endif
    #pragma push_macro("STRICT")
    #pragma push_macro("DELETE")
    #pragma push_macro("ERROR")
    #pragma push_macro("IN")
    #pragma push_macro("OUT")
    #pragma push_macro("min")
    #pragma push_macro("max")
    #undef STRICT
    #undef DELETE
    #undef ERROR
    #undef IN
    #undef OUT
    #undef min
    #undef max
    #include <windows.h>
    #include <fcntl.h>
    #include <io.h>
    #pragma pop_macro("max")
    #pragma pop_macro("min")
    #pragma pop_macro("OUT")
    #pragma pop_macro("IN")
    #pragma pop_macro("ERROR")
    #pragma pop_macro("DELETE")
    #pragma pop_macro("STRICT")
#else
    #include <cerrno>
    #include <dlfcn.h>
    #include <fcntl.h>
    #include <poll.h>
    #include <signal.h>
    #include <sys/stat.h>
    #include <sys/types.h>
    #include <sys/wait.h>
    #include <unistd.h>
#endif

namespace worldloom::package {

namespace worker_ipc_detail {

namespace {

[[nodiscard]] bool EncodeWlw1Frame(const core::Value& msg, std::vector<uint8_t>& out_frame) {
    std::string json;
    if (core::SerializeCanonicalJson(msg, json) != core::JsonError::NONE) return false;
    const uint32_t len = static_cast<uint32_t>(json.size());
    out_frame.clear();
    out_frame.reserve(8u + json.size());
    out_frame.push_back(static_cast<uint8_t>('W'));
    out_frame.push_back(static_cast<uint8_t>('L'));
    out_frame.push_back(static_cast<uint8_t>('W'));
    out_frame.push_back(static_cast<uint8_t>('1'));
    out_frame.push_back(static_cast<uint8_t>(len & 0xFFu));
    out_frame.push_back(static_cast<uint8_t>((len >> 8u) & 0xFFu));
    out_frame.push_back(static_cast<uint8_t>((len >> 16u) & 0xFFu));
    out_frame.push_back(static_cast<uint8_t>((len >> 24u) & 0xFFu));
    out_frame.insert(out_frame.end(), json.begin(), json.end());
    return true;
}

[[nodiscard]] uint32_t DecodeU32LE(const uint8_t* p) noexcept {
    return static_cast<uint32_t>(p[0]) |
           (static_cast<uint32_t>(p[1]) << 8u) |
           (static_cast<uint32_t>(p[2]) << 16u) |
           (static_cast<uint32_t>(p[3]) << 24u);
}

#if defined(_WIN32)
[[nodiscard]] HANDLE ToHandle(std::uintptr_t h) noexcept {
    return reinterpret_cast<HANDLE>(h);
}

[[nodiscard]] std::uintptr_t FromHandle(HANDLE h) noexcept {
    return reinterpret_cast<std::uintptr_t>(h);
}

[[nodiscard]] std::wstring QuoteWindowsArg(const std::wstring& arg) {
    if (!arg.empty() && arg.find_first_of(L" \t\n\v\"") == std::wstring::npos) {
        return arg;
    }
    std::wstring out;
    out.push_back(L'"');
    for (auto it = arg.begin();; ++it) {
        size_t backslashes = 0;
        while (it != arg.end() && *it == L'\\') {
            ++it;
            ++backslashes;
        }
        if (it == arg.end()) {
            out.append(backslashes * 2u, L'\\');
            break;
        }
        if (*it == L'"') {
            out.append(backslashes * 2u + 1u, L'\\');
            out.push_back(L'"');
        } else {
            out.append(backslashes, L'\\');
            out.push_back(*it);
        }
    }
    out.push_back(L'"');
    return out;
}

[[nodiscard]] std::wstring BuildWindowsCommandLine(
    std::string_view exe,
    const std::vector<std::string>& args
) {
    std::wstring cmd = QuoteWindowsArg(Utf8ToWide(exe));
    for (const auto& a : args) {
        cmd.push_back(L' ');
        cmd.append(QuoteWindowsArg(Utf8ToWide(a)));
    }
    return cmd;
}

[[nodiscard]] bool WriteAllWin32(HANDLE h, const void* data, size_t len) noexcept {
    const auto* ptr = static_cast<const uint8_t*>(data);
    size_t sent = 0;
    while (sent < len) {
        const DWORD chunk = static_cast<DWORD>((std::min<size_t>)(len - sent, 65536u));
        DWORD written = 0;
        if (!::WriteFile(h, ptr + sent, chunk, &written, nullptr) || written == 0) {
            return false;
        }
        sent += written;
    }
    return true;
}

void DrainWin32PipeNonBlocking(HANDLE pipe, std::string& dst, size_t max_bytes) {
    if (pipe == INVALID_HANDLE_VALUE) return;
    char buf[4096];
    for (;;) {
        DWORD avail = 0;
        if (!::PeekNamedPipe(pipe, nullptr, 0, nullptr, &avail, nullptr) || avail == 0) {
            break;
        }
        const DWORD to_read = (std::min<DWORD>)(avail, static_cast<DWORD>(sizeof(buf)));
        DWORD got = 0;
        if (!::ReadFile(pipe, buf, to_read, &got, nullptr) || got == 0) {
            break;
        }
        if (dst.size() < max_bytes) {
            const size_t keep = (std::min<size_t>)(got, max_bytes - dst.size());
            dst.append(buf, keep);
        }
    }
}
#else
[[nodiscard]] bool WriteAllPosix(int fd, const void* data, size_t len) noexcept {
    const auto* ptr = static_cast<const uint8_t*>(data);
    size_t sent = 0;
    while (sent < len) {
        const ssize_t w = ::write(fd, ptr + sent, len - sent);
        if (w < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        if (w == 0) return false;
        sent += static_cast<size_t>(w);
    }
    return true;
}
#endif

} // namespace

#if defined(_WIN32)
std::wstring Utf8ToWide(std::string_view s) {
    if (s.empty()) return {};
    const int needed = ::MultiByteToWideChar(
        CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    if (needed <= 0) return {};
    std::wstring w(static_cast<size_t>(needed), L'\0');
    ::MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), w.data(), needed);
    return w;
}
#endif

} // namespace worker_ipc_detail

SubprocessRunResult RunSubprocessWithTimeout(const SubprocessRunOptions& opts) {
    SubprocessRunResult res;
    if (opts.executable.empty()) {
        res.launch_error = "Empty executable path";
        return res;
    }

#if defined(_WIN32)
    SECURITY_ATTRIBUTES sa{};
    sa.nLength = sizeof(sa);
    sa.bInheritHandle = TRUE;
    sa.lpSecurityDescriptor = nullptr;

    HANDLE in_r = INVALID_HANDLE_VALUE, in_w = INVALID_HANDLE_VALUE;
    HANDLE out_r = INVALID_HANDLE_VALUE, out_w = INVALID_HANDLE_VALUE;
    HANDLE err_r = INVALID_HANDLE_VALUE, err_w = INVALID_HANDLE_VALUE;

    auto close_all = [&]() {
        auto cl = [](HANDLE& h) {
            if (h != INVALID_HANDLE_VALUE && h != nullptr) {
                ::CloseHandle(h);
                h = INVALID_HANDLE_VALUE;
            }
        };
        cl(in_r); cl(in_w); cl(out_r); cl(out_w); cl(err_r); cl(err_w);
    };

    if (!::CreatePipe(&in_r, &in_w, &sa, 0) ||
        !::CreatePipe(&out_r, &out_w, &sa, 0) ||
        !::CreatePipe(&err_r, &err_w, &sa, 0)) {
        close_all();
        res.launch_error = "CreatePipe failed";
        return res;
    }
    ::SetHandleInformation(in_w, HANDLE_FLAG_INHERIT, 0);
    ::SetHandleInformation(out_r, HANDLE_FLAG_INHERIT, 0);
    ::SetHandleInformation(err_r, HANDLE_FLAG_INHERIT, 0);

    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = in_r;
    si.hStdOutput = out_w;
    si.hStdError = err_w;

    PROCESS_INFORMATION pi{};
    std::wstring cmdline = worker_ipc_detail::BuildWindowsCommandLine(opts.executable, opts.args);
    std::wstring workdir = worker_ipc_detail::Utf8ToWide(opts.working_directory);
    const LPCWSTR workdir_ptr = workdir.empty() ? nullptr : workdir.c_str();

    const BOOL ok = ::CreateProcessW(
        nullptr,
        cmdline.data(),
        nullptr,
        nullptr,
        TRUE,
        CREATE_NO_WINDOW,
        nullptr,
        workdir_ptr,
        &si,
        &pi);

    ::CloseHandle(in_r); in_r = INVALID_HANDLE_VALUE;
    ::CloseHandle(out_w); out_w = INVALID_HANDLE_VALUE;
    ::CloseHandle(err_w); err_w = INVALID_HANDLE_VALUE;

    if (!ok) {
        const DWORD err = ::GetLastError();
        close_all();
        res.launch_error = "CreateProcessW failed with Win32 error " + std::to_string(err);
        return res;
    }

    res.launched = true;
    res.pid = static_cast<uint64_t>(pi.dwProcessId);

    if (!opts.stdin_bytes.empty()) {
        static_cast<void>(worker_ipc_detail::WriteAllWin32(
            in_w, opts.stdin_bytes.data(), opts.stdin_bytes.size()));
    }
    ::CloseHandle(in_w);
    in_w = INVALID_HANDLE_VALUE;

    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(opts.timeout_ms);
    bool exited = false;
    for (;;) {
        worker_ipc_detail::DrainWin32PipeNonBlocking(out_r, res.stdout_text, opts.max_output_bytes);
        worker_ipc_detail::DrainWin32PipeNonBlocking(err_r, res.stderr_text, opts.max_output_bytes);
        const DWORD w = ::WaitForSingleObject(pi.hProcess, 5u);
        if (w == WAIT_OBJECT_0) {
            exited = true;
            break;
        }
        if (opts.timeout_ms > 0 && std::chrono::steady_clock::now() >= deadline) {
            break;
        }
    }

    if (!exited) {
        res.timed_out = true;
        ::TerminateProcess(pi.hProcess, 124u);
        ::WaitForSingleObject(pi.hProcess, 2000u);
        res.exit_code = 124;
    } else {
        DWORD ec = 0;
        ::GetExitCodeProcess(pi.hProcess, &ec);
        res.exit_code = static_cast<int>(ec);
    }
    worker_ipc_detail::DrainWin32PipeNonBlocking(out_r, res.stdout_text, opts.max_output_bytes);
    worker_ipc_detail::DrainWin32PipeNonBlocking(err_r, res.stderr_text, opts.max_output_bytes);

    ::CloseHandle(pi.hThread);
    ::CloseHandle(pi.hProcess);
    close_all();
    return res;
#else
    int in_pipe[2]{-1, -1};
    int out_pipe[2]{-1, -1};
    int err_pipe[2]{-1, -1};
    if (::pipe(in_pipe) != 0 || ::pipe(out_pipe) != 0 || ::pipe(err_pipe) != 0) {
        for (int fd : {in_pipe[0], in_pipe[1], out_pipe[0], out_pipe[1], err_pipe[0], err_pipe[1]}) {
            if (fd >= 0) ::close(fd);
        }
        res.launch_error = "pipe failed";
        return res;
    }

    const pid_t pid = ::fork();
    if (pid < 0) {
        for (int fd : {in_pipe[0], in_pipe[1], out_pipe[0], out_pipe[1], err_pipe[0], err_pipe[1]}) {
            ::close(fd);
        }
        res.launch_error = "fork failed";
        return res;
    }

    if (pid == 0) {
        ::dup2(in_pipe[0], STDIN_FILENO);
        ::dup2(out_pipe[1], STDOUT_FILENO);
        ::dup2(err_pipe[1], STDERR_FILENO);
        ::close(in_pipe[0]); ::close(in_pipe[1]);
        ::close(out_pipe[0]); ::close(out_pipe[1]);
        ::close(err_pipe[0]); ::close(err_pipe[1]);
        if (!opts.working_directory.empty()) {
            if (::chdir(opts.working_directory.c_str()) != 0) ::_exit(127);
        }
        std::vector<char*> argv;
        argv.reserve(opts.args.size() + 2u);
        std::string exe_copy = opts.executable;
        std::vector<std::string> args_copy = opts.args;
        argv.push_back(exe_copy.data());
        for (auto& a : args_copy) argv.push_back(a.data());
        argv.push_back(nullptr);
        ::execvp(exe_copy.c_str(), argv.data());
        ::_exit(127);
    }

    ::close(in_pipe[0]);
    ::close(out_pipe[1]);
    ::close(err_pipe[1]);
    res.launched = true;
    res.pid = static_cast<uint64_t>(pid);

    if (!opts.stdin_bytes.empty()) {
        static_cast<void>(worker_ipc_detail::WriteAllPosix(
            in_pipe[1], opts.stdin_bytes.data(), opts.stdin_bytes.size()));
    }
    ::close(in_pipe[1]);

    ::fcntl(out_pipe[0], F_SETFL, ::fcntl(out_pipe[0], F_GETFL, 0) | O_NONBLOCK);
    ::fcntl(err_pipe[0], F_SETFL, ::fcntl(err_pipe[0], F_GETFL, 0) | O_NONBLOCK);

    auto drain_fd = [&](int fd, std::string& dst, bool& open_flag) {
        if (!open_flag) return;
        char buf[4096];
        for (;;) {
            const ssize_t n = ::read(fd, buf, sizeof(buf));
            if (n > 0) {
                if (dst.size() < opts.max_output_bytes) {
                    const size_t keep = (std::min<size_t>)(static_cast<size_t>(n), opts.max_output_bytes - dst.size());
                    dst.append(buf, keep);
                }
            } else if (n == 0) {
                open_flag = false;
                break;
            } else {
                if (errno == EAGAIN || errno == EWOULDBLOCK) break;
                if (errno == EINTR) continue;
                open_flag = false;
                break;
            }
        }
    };

    bool out_open = true, err_open = true, exited = false;
    int status = 0;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(opts.timeout_ms);
    while (!exited || out_open || err_open) {
        struct pollfd fds[2]{
            {out_open ? out_pipe[0] : -1, POLLIN, 0},
            {err_open ? err_pipe[0] : -1, POLLIN, 0},
        };
        ::poll(fds, 2, 10);
        drain_fd(out_pipe[0], res.stdout_text, out_open);
        drain_fd(err_pipe[0], res.stderr_text, err_open);
        if (!exited) {
            const pid_t wp = ::waitpid(pid, &status, WNOHANG);
            if (wp == pid) {
                exited = true;
            } else if (opts.timeout_ms > 0 && std::chrono::steady_clock::now() >= deadline) {
                res.timed_out = true;
                ::kill(pid, SIGKILL);
                ::waitpid(pid, &status, 0);
                exited = true;
                break;
            }
        }
    }

    ::close(out_pipe[0]);
    ::close(err_pipe[0]);
    if (res.timed_out) {
        res.exit_code = 124;
    } else if (WIFEXITED(status)) {
        res.exit_code = WEXITSTATUS(status);
    } else if (WIFSIGNALED(status)) {
        res.exit_code = 128 + WTERMSIG(status);
    }
    return res;
#endif
}

ProcessWorkerSandboxHost::~ProcessWorkerSandboxHost() {
    Stop(200);
}

ProcessWorkerSandboxHost::ProcessWorkerSandboxHost(ProcessWorkerSandboxHost&& other) noexcept {
    *this = std::move(other);
}

ProcessWorkerSandboxHost& ProcessWorkerSandboxHost::operator=(ProcessWorkerSandboxHost&& other) noexcept {
    if (this == &other) return *this;
    Stop(200);
#if defined(_WIN32)
    h_process_ = std::exchange(other.h_process_, kInvalidNative);
    h_write_stdin_ = std::exchange(other.h_write_stdin_, kInvalidNative);
    h_read_stdout_ = std::exchange(other.h_read_stdout_, kInvalidNative);
#else
    pid_ = std::exchange(other.pid_, -1);
    write_stdin_fd_ = std::exchange(other.write_stdin_fd_, -1);
    read_stdout_fd_ = std::exchange(other.read_stdout_fd_, -1);
#endif
    worker_pid_ = std::exchange(other.worker_pid_, 0);
    exited_unexpectedly_ = std::exchange(other.exited_unexpectedly_, false);
    timed_out_ = std::exchange(other.timed_out_, false);
    last_exit_code_ = std::exchange(other.last_exit_code_, 0);
    return *this;
}

bool ProcessWorkerSandboxHost::Start(
    std::string_view executable,
    const std::vector<std::string>& args,
    std::string_view working_directory,
    std::string* out_error
) {
    Stop(200);
    exited_unexpectedly_ = false;
    timed_out_ = false;
    last_exit_code_ = 0;

#if defined(_WIN32)
    SECURITY_ATTRIBUTES sa{};
    sa.nLength = sizeof(sa);
    sa.bInheritHandle = TRUE;

    HANDLE in_r = INVALID_HANDLE_VALUE, in_w = INVALID_HANDLE_VALUE;
    HANDLE out_r = INVALID_HANDLE_VALUE, out_w = INVALID_HANDLE_VALUE;
    if (!::CreatePipe(&in_r, &in_w, &sa, 0) || !::CreatePipe(&out_r, &out_w, &sa, 0)) {
        if (in_r != INVALID_HANDLE_VALUE) ::CloseHandle(in_r);
        if (in_w != INVALID_HANDLE_VALUE) ::CloseHandle(in_w);
        if (out_r != INVALID_HANDLE_VALUE) ::CloseHandle(out_r);
        if (out_w != INVALID_HANDLE_VALUE) ::CloseHandle(out_w);
        if (out_error) *out_error = "CreatePipe failed";
        return false;
    }
    ::SetHandleInformation(in_w, HANDLE_FLAG_INHERIT, 0);
    ::SetHandleInformation(out_r, HANDLE_FLAG_INHERIT, 0);

    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = in_r;
    si.hStdOutput = out_w;
    si.hStdError = ::GetStdHandle(STD_ERROR_HANDLE);

    PROCESS_INFORMATION pi{};
    std::wstring cmdline = worker_ipc_detail::BuildWindowsCommandLine(executable, args);
    std::wstring workdir = worker_ipc_detail::Utf8ToWide(working_directory);
    const BOOL ok = ::CreateProcessW(
        nullptr, cmdline.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW,
        nullptr, workdir.empty() ? nullptr : workdir.c_str(), &si, &pi);

    ::CloseHandle(in_r);
    ::CloseHandle(out_w);
    if (!ok) {
        const DWORD err = ::GetLastError();
        ::CloseHandle(in_w);
        ::CloseHandle(out_r);
        if (out_error) *out_error = "CreateProcessW failed: " + std::to_string(err);
        return false;
    }
    ::CloseHandle(pi.hThread);
    h_process_ = worker_ipc_detail::FromHandle(pi.hProcess);
    h_write_stdin_ = worker_ipc_detail::FromHandle(in_w);
    h_read_stdout_ = worker_ipc_detail::FromHandle(out_r);
    worker_pid_ = static_cast<uint64_t>(pi.dwProcessId);
    return true;
#else
    int in_p[2]{-1, -1};
    int out_p[2]{-1, -1};
    if (::pipe(in_p) != 0 || ::pipe(out_p) != 0) {
        if (in_p[0] >= 0) { ::close(in_p[0]); ::close(in_p[1]); }
        if (out_p[0] >= 0) { ::close(out_p[0]); ::close(out_p[1]); }
        if (out_error) *out_error = "pipe failed";
        return false;
    }
    const pid_t pid = ::fork();
    if (pid < 0) {
        ::close(in_p[0]); ::close(in_p[1]); ::close(out_p[0]); ::close(out_p[1]);
        if (out_error) *out_error = "fork failed";
        return false;
    }
    if (pid == 0) {
        ::dup2(in_p[0], STDIN_FILENO);
        ::dup2(out_p[1], STDOUT_FILENO);
        ::close(in_p[0]); ::close(in_p[1]);
        ::close(out_p[0]); ::close(out_p[1]);
        if (!working_directory.empty()) {
            if (::chdir(std::string(working_directory).c_str()) != 0) ::_exit(127);
        }
        std::vector<char*> argv;
        std::string exe_copy(executable);
        std::vector<std::string> args_copy = args;
        argv.push_back(exe_copy.data());
        for (auto& a : args_copy) argv.push_back(a.data());
        argv.push_back(nullptr);
        ::execvp(exe_copy.c_str(), argv.data());
        ::_exit(127);
    }
    ::close(in_p[0]);
    ::close(out_p[1]);
    pid_ = static_cast<int>(pid);
    write_stdin_fd_ = in_p[1];
    read_stdout_fd_ = out_p[0];
    worker_pid_ = static_cast<uint64_t>(pid);
    return true;
#endif
}

bool ProcessWorkerSandboxHost::IsRunning() const noexcept {
#if defined(_WIN32)
    if (h_process_ == kInvalidNative) return false;
    return ::WaitForSingleObject(worker_ipc_detail::ToHandle(h_process_), 0) == WAIT_TIMEOUT;
#else
    if (pid_ <= 0) return false;
    int status = 0;
    return ::waitpid(static_cast<pid_t>(pid_), &status, WNOHANG) == 0;
#endif
}

bool ProcessWorkerSandboxHost::SendRequestWithTimeout(
    const core::Value& request,
    core::Value& out_response,
    uint64_t timeout_ms,
    std::string* out_error
) {
    if (!IsRunning()) {
        exited_unexpectedly_ = true;
        if (out_error) *out_error = "Worker process is not running";
        return false;
    }
    std::vector<uint8_t> frame;
    if (!worker_ipc_detail::EncodeWlw1Frame(request, frame)) {
        if (out_error) *out_error = "Failed encoding request to JSON";
        return false;
    }

#if defined(_WIN32)
    if (!worker_ipc_detail::WriteAllWin32(worker_ipc_detail::ToHandle(h_write_stdin_), frame.data(), frame.size())) {
        MarkDeadAndReap();
        if (out_error) *out_error = "Failed writing WLW1 frame to worker stdin";
        return false;
    }
#else
    if (!worker_ipc_detail::WriteAllPosix(write_stdin_fd_, frame.data(), frame.size())) {
        MarkDeadAndReap();
        if (out_error) *out_error = "Failed writing WLW1 frame to worker stdin";
        return false;
    }
#endif

    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
    std::vector<uint8_t> hdr(8u);
    if (!ReadExactWithDeadline(hdr.data(), hdr.size(), deadline)) {
        if (timed_out_ && out_error) *out_error = "Worker timed out before header";
        else if (out_error) *out_error = "Worker closed pipe before response header";
        return false;
    }
    if (hdr[0] != 'W' || hdr[1] != 'L' || hdr[2] != 'W' || hdr[3] != '1') {
        KillAndReap();
        if (out_error) *out_error = "Invalid WLW1 frame magic from worker";
        return false;
    }
    const uint32_t payload_len = worker_ipc_detail::DecodeU32LE(hdr.data() + 4);
    if (payload_len > kMaxWorkerFrameBytes) {
        KillAndReap();
        if (out_error) *out_error = "WLW1 frame exceeds maximum payload size";
        return false;
    }
    std::string payload(payload_len, '\0');
    if (payload_len > 0 && !ReadExactWithDeadline(payload.data(), payload.size(), deadline)) {
        if (out_error) *out_error = timed_out_ ? "Worker timed out during payload" : "Worker crashed during payload";
        return false;
    }

    core::JsonDiagnostic jdiag;
    if (core::ParseJson(payload, out_response, &jdiag) != core::JsonError::NONE) {
        if (out_error) *out_error = "Malformed JSON payload from worker: " + jdiag.message;
        return false;
    }
    return true;
}

void ProcessWorkerSandboxHost::Stop(uint64_t grace_ms) noexcept {
#if defined(_WIN32)
    if (h_write_stdin_ != kInvalidNative) {
        ::CloseHandle(worker_ipc_detail::ToHandle(h_write_stdin_));
        h_write_stdin_ = kInvalidNative;
    }
    if (h_process_ != kInvalidNative) {
        HANDLE hp = worker_ipc_detail::ToHandle(h_process_);
        if (::WaitForSingleObject(hp, static_cast<DWORD>(grace_ms)) != WAIT_OBJECT_0) {
            ::TerminateProcess(hp, 0u);
            ::WaitForSingleObject(hp, 1000u);
        }
        DWORD ec = 0;
        ::GetExitCodeProcess(hp, &ec);
        last_exit_code_ = static_cast<int>(ec);
        ::CloseHandle(hp);
        h_process_ = kInvalidNative;
    }
    if (h_read_stdout_ != kInvalidNative) {
        ::CloseHandle(worker_ipc_detail::ToHandle(h_read_stdout_));
        h_read_stdout_ = kInvalidNative;
    }
#else
    if (write_stdin_fd_ >= 0) {
        ::close(write_stdin_fd_);
        write_stdin_fd_ = -1;
    }
    if (pid_ > 0) {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(grace_ms);
        int status = 0;
        bool reaped = false;
        while (std::chrono::steady_clock::now() < deadline) {
            if (::waitpid(static_cast<pid_t>(pid_), &status, WNOHANG) == pid_) {
                reaped = true;
                break;
            }
            ::usleep(5000);
        }
        if (!reaped) {
            ::kill(static_cast<pid_t>(pid_), SIGKILL);
            ::waitpid(static_cast<pid_t>(pid_), &status, 0);
        }
        last_exit_code_ = WIFEXITED(status) ? WEXITSTATUS(status) : 128;
        pid_ = -1;
    }
    if (read_stdout_fd_ >= 0) {
        ::close(read_stdout_fd_);
        read_stdout_fd_ = -1;
    }
#endif
}

void ProcessWorkerSandboxHost::MarkDeadAndReap() noexcept {
    exited_unexpectedly_ = true;
#if defined(_WIN32)
    if (h_process_ != kInvalidNative) {
        HANDLE hp = worker_ipc_detail::ToHandle(h_process_);
        ::WaitForSingleObject(hp, 500u);
        DWORD ec = 0;
        if (::GetExitCodeProcess(hp, &ec) && ec != STILL_ACTIVE) {
            last_exit_code_ = static_cast<int>(ec);
        }
    }
#else
    if (pid_ > 0) {
        int status = 0;
        if (::waitpid(static_cast<pid_t>(pid_), &status, 0) == pid_) {
            last_exit_code_ = WIFEXITED(status) ? WEXITSTATUS(status) : 128;
            pid_ = -1;
        }
    }
#endif
}

void ProcessWorkerSandboxHost::KillAndReap() noexcept {
#if defined(_WIN32)
    if (h_process_ != kInvalidNative) {
        HANDLE hp = worker_ipc_detail::ToHandle(h_process_);
        ::TerminateProcess(hp, 124u);
        ::WaitForSingleObject(hp, 1000u);
        DWORD ec = 124u;
        ::GetExitCodeProcess(hp, &ec);
        last_exit_code_ = static_cast<int>(ec);
    }
#else
    if (pid_ > 0) {
        ::kill(static_cast<pid_t>(pid_), SIGKILL);
        int status = 0;
        ::waitpid(static_cast<pid_t>(pid_), &status, 0);
        last_exit_code_ = 124;
        pid_ = -1;
    }
#endif
}

bool ProcessWorkerSandboxHost::ReadExactWithDeadline(
    void* dst,
    size_t len,
    std::chrono::steady_clock::time_point deadline
) noexcept {
#if defined(_WIN32)
    HANDLE hp = worker_ipc_detail::ToHandle(h_process_);
    HANDLE hr = worker_ipc_detail::ToHandle(h_read_stdout_);
    auto* out = static_cast<uint8_t*>(dst);
    size_t got_total = 0;
    while (got_total < len) {
        DWORD avail = 0;
        if (!::PeekNamedPipe(hr, nullptr, 0, nullptr, &avail, nullptr)) {
            MarkDeadAndReap();
            return false;
        }
        if (avail > 0) {
            const DWORD want = static_cast<DWORD>((std::min<size_t>)(avail, len - got_total));
            DWORD got = 0;
            if (!::ReadFile(hr, out + got_total, want, &got, nullptr) || got == 0) {
                MarkDeadAndReap();
                return false;
            }
            got_total += got;
            continue;
        }
        if (::WaitForSingleObject(hp, 2u) == WAIT_OBJECT_0) {
            DWORD tail = 0;
            if (::PeekNamedPipe(hr, nullptr, 0, nullptr, &tail, nullptr) && tail > 0) {
                continue;
            }
            MarkDeadAndReap();
            return false;
        }
        if (std::chrono::steady_clock::now() >= deadline) {
            timed_out_ = true;
            KillAndReap();
            return false;
        }
    }
    return true;
#else
    auto* out = static_cast<uint8_t*>(dst);
    size_t got_total = 0;
    while (got_total < len) {
        const auto now = std::chrono::steady_clock::now();
        if (now >= deadline) {
            timed_out_ = true;
            KillAndReap();
            return false;
        }
        const auto rem_ms = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now).count();
        struct pollfd pfd{read_stdout_fd_, POLLIN, 0};
        const int pr = ::poll(&pfd, 1, static_cast<int>((std::min<int64_t>)(rem_ms, 50)));
        if (pr < 0) {
            if (errno == EINTR) continue;
            MarkDeadAndReap();
            return false;
        }
        if (pr == 0) continue;
        if (pfd.revents & (POLLIN | POLLHUP | POLLERR)) {
            const ssize_t r = ::read(read_stdout_fd_, out + got_total, len - got_total);
            if (r > 0) {
                got_total += static_cast<size_t>(r);
                continue;
            }
            if (r == 0) {
                MarkDeadAndReap();
                return false;
            }
            if (errno == EINTR) continue;
            MarkDeadAndReap();
            return false;
        }
    }
    return true;
#endif
}

int RunWorkerProcessLoop(WorkerRequestHandler handler) {
#if defined(_WIN32)
    ::_setmode(::_fileno(stdin), _O_BINARY);
    ::_setmode(::_fileno(stdout), _O_BINARY);
    HANDLE h_in = ::GetStdHandle(STD_INPUT_HANDLE);
    HANDLE h_out = ::GetStdHandle(STD_OUTPUT_HANDLE);
    auto read_exact = [&](void* dst, size_t len) -> bool {
        auto* p = static_cast<uint8_t*>(dst);
        size_t got = 0;
        while (got < len) {
            DWORD chunk = static_cast<DWORD>((std::min<size_t>)(len - got, 65536u));
            DWORD r = 0;
            if (!::ReadFile(h_in, p + got, chunk, &r, nullptr) || r == 0) return false;
            got += r;
        }
        return true;
    };
    auto write_all = [&](const void* src, size_t len) -> bool {
        if (!worker_ipc_detail::WriteAllWin32(h_out, src, len)) return false;
        ::FlushFileBuffers(h_out);
        return true;
    };
#else
    auto read_exact = [&](void* dst, size_t len) -> bool {
        auto* p = static_cast<uint8_t*>(dst);
        size_t got = 0;
        while (got < len) {
            const ssize_t r = ::read(STDIN_FILENO, p + got, len - got);
            if (r == 0) return false;
            if (r < 0) {
                if (errno == EINTR) continue;
                return false;
            }
            got += static_cast<size_t>(r);
        }
        return true;
    };
    auto write_all = [&](const void* src, size_t len) -> bool {
        return worker_ipc_detail::WriteAllPosix(STDOUT_FILENO, src, len);
    };
#endif

    for (;;) {
        uint8_t hdr[8]{};
        if (!read_exact(hdr, sizeof(hdr))) break;
        if (hdr[0] != 'W' || hdr[1] != 'L' || hdr[2] != 'W' || hdr[3] != '1') return 2;
        const uint32_t plen = worker_ipc_detail::DecodeU32LE(hdr + 4);
        if (plen > kMaxWorkerFrameBytes) return 3;
        std::string raw(plen, '\0');
        if (plen > 0 && !read_exact(raw.data(), plen)) return 4;
        core::Value req;
        core::JsonDiagnostic jdiag;
        if (core::ParseJson(raw, req, &jdiag) != core::JsonError::NONE) return 5;

        std::string op;
        static_cast<void>(core::common_detail::ReadString(req, "op", op));
        core::Value resp;
        if (op == "shutdown") {
            resp = core::common_detail::MakeObject(core::Value::Object{
                {"ok", core::Value{true}},
                {"op", core::Value{"shutdown"}},
            });
            std::vector<uint8_t> out_frame;
            if (worker_ipc_detail::EncodeWlw1Frame(resp, out_frame)) {
                static_cast<void>(write_all(out_frame.data(), out_frame.size()));
            }
            break;
        }
        const bool keep_going = handler(req, resp);
        std::vector<uint8_t> out_frame;
        if (!worker_ipc_detail::EncodeWlw1Frame(resp, out_frame) ||
            !write_all(out_frame.data(), out_frame.size())) return 6;
        if (!keep_going) break;
    }
    return 0;
}

bool DynamicLibraryHandle::Open(std::string_view file_path, std::string* out_error) {
    Close();
    if (!core::IsValidPathString(file_path) || file_path.empty()) {
        if (out_error) *out_error = "Invalid shared library path";
        return false;
    }
#if defined(_WIN32)
    const std::wstring wide = worker_ipc_detail::Utf8ToWide(file_path);
    const bool absolute=std::filesystem::path(wide).is_absolute();
    HMODULE mod = ::LoadLibraryExW(wide.c_str(),nullptr,absolute?
        LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR|LOAD_LIBRARY_SEARCH_DEFAULT_DIRS:0);
    if (mod == nullptr) {
        if (out_error) *out_error = "LoadLibraryExW failed with Win32 error " + std::to_string(::GetLastError());
        return false;
    }
    handle_ = static_cast<void*>(mod);
#else
    void* mod = ::dlopen(std::string(file_path).c_str(), RTLD_NOW | RTLD_LOCAL);
    if (mod == nullptr) {
        const char* err = ::dlerror();
        if (out_error) *out_error = err ? std::string(err) : "dlopen failed";
        return false;
    }
    handle_ = mod;
#endif
    path_ = std::string(file_path);
    return true;
}

void DynamicLibraryHandle::Close() noexcept {
    if (handle_ == nullptr) return;
#if defined(_WIN32)
    ::FreeLibrary(static_cast<HMODULE>(handle_));
#else
    ::dlclose(handle_);
#endif
    handle_ = nullptr;
}

void* DynamicLibraryHandle::GetRawSymbol(const char* symbol_name) const noexcept {
    if (handle_ == nullptr || symbol_name == nullptr) return nullptr;
#if defined(_WIN32)
    return reinterpret_cast<void*>(::GetProcAddress(static_cast<HMODULE>(handle_), symbol_name));
#else
    return ::dlsym(handle_, symbol_name);
#endif
}

bool WorldPackageInstallSession::CreateInstallDirectory(const std::filesystem::path& path) noexcept {
#if defined(_WIN32)
    return ::CreateDirectoryW(path.c_str(), nullptr) != FALSE;
#else
    return ::mkdir(path.c_str(), 0777) == 0;
#endif
}

} // namespace worldloom::package
