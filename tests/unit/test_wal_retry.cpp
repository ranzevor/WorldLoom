#include <worldloom/kernel/wal_persistence.hpp>

#include <array>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <span>
#include <vector>
#if !defined(_WIN32)
#include <csignal>
#include <fcntl.h>
#include <sys/resource.h>
#include <unistd.h>
#endif

#if defined(WORLDLOOM_WAL_TEST_SYSCALL_WRAP)
// 只在native边界注入一次EINTR；其后的写入和同步调用真实系统实现。
namespace {
bool interrupt_write = false;
bool interrupt_sync = false;
unsigned int interrupted_writes = 0;
unsigned int interrupted_syncs = 0;
unsigned int native_writes = 0;
unsigned int native_syncs = 0;
}
extern "C" ssize_t __real_pwrite(int, const void*, size_t, off_t);
extern "C" int __real_fdatasync(int);
extern "C" ssize_t __wrap_pwrite(int fd, const void* data, size_t size, off_t offset) {
    if (interrupt_write) {
        interrupt_write = false;
        ++interrupted_writes;
        errno = EINTR;
        return -1;
    }
    ++native_writes;
    return __real_pwrite(fd, data, size, offset);
}
extern "C" int __wrap_fdatasync(int fd) {
    if (interrupt_sync) {
        interrupt_sync = false;
        ++interrupted_syncs;
        errno = EINTR;
        return -1;
    }
    ++native_syncs;
    return __real_fdatasync(fd);
}
#endif

#if defined(WORLDLOOM_WAL_TEST_NATIVE_CLOSE_WRAP) && !defined(_WIN32)
// 先关闭文件，再由链接包装函数返回 EIO，检查关闭返回错误的处理。
namespace {
bool fail_next_close = false;
int failed_closed_fd = -1;
int injected_real_close_result = -2;
int keeper_fd = -1;
unsigned int close_injections = 0;
unsigned int native_close_calls = 0;
unsigned int protected_keeper_close_calls = 0;
}
extern "C" int __real_close(int);
extern "C" int __wrap_close(int fd) {
    ++native_close_calls;
    if (keeper_fd >= 0 && fd == keeper_fd) ++protected_keeper_close_calls;
    const int result = __real_close(fd);
    if (fail_next_close) {
        fail_next_close = false;
        failed_closed_fd = fd;
        injected_real_close_result = result;
        ++close_injections;
        errno = EIO;
        return -1;
    }
    return result;
}
#endif

namespace {
using namespace worldloom::kernel;
unsigned int checks = 0;
unsigned int failures = 0;
void Check(bool condition, const char* label) {
    ++checks;
    if (!condition) { ++failures; std::fprintf(stderr, "FAIL %s\n", label); }
}
std::vector<u8> Read(const char* name) {
    std::ifstream input(name, std::ios::binary);
    return {std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
}
std::array<AtomicComponentPatch, 2> Patches() {
    std::array<AtomicComponentPatch, 2> result{};
    for (size_t index = 0; index < result.size(); ++index) {
        result[index].target_entity_idx = 42;
        result[index].target_entity_gen = 7;
        result[index].component_type_id = 3;
        result[index].field_offset = static_cast<u16>(index * 4);
        result[index].op_code = PatchOpCode::PATCH_OP_ADD_SCALAR;
        result[index].data_type = PatchDataType::TYPE_F32;
        result[index].payload_value.val_f32 = index == 0 ? 7.0f : 3.0f;
    }
    return result;
}
void Queue(WalWriter& writer) {
    const auto patches = Patches();
    for (size_t index = 0; index < patches.size(); ++index) {
        Check(writer.WriteTransaction(index + 1, index + 1, std::span(&patches[index], 1), index + 100) ==
            ErrorCode::SUCCESS, "real two-record queue");
    }
    Check(writer.GetFileOffset() == 8192, "two canonical frames accepted");
}
void CheckRestored(const char* name, const std::vector<u8>& expected) {
    Check(Read(name) == expected && std::filesystem::file_size(name) == 8192,
        "retry overwrites original range with exact complete bytes");
    std::vector<AtomicComponentPatch> replayed;
    const auto result = WalRecoveryEngine::RecoverAndReplay(name, replayed);
    const auto patches = Patches();
    Check(result.error_code == ErrorCode::SUCCESS && result.recovered_revision == 2 &&
        result.total_transactions_replayed == 2 && result.valid_bytes_processed == 8192,
        "retry recovers two unique transactions exactly once");
    Check(replayed.size() == patches.size() &&
        std::memcmp(replayed.data(), patches.data(), sizeof(patches)) == 0,
        "retry preserves all patch identities and values");
}
#if !defined(_WIN32)
struct FileSizeLimit {
    rlimit original{};
    decltype(std::signal(SIGXFSZ, SIG_IGN)) old_signal = SIG_ERR;
    bool captured = false;
    bool limited = false;
    bool Apply() {
        captured = ::getrlimit(RLIMIT_FSIZE, &original) == 0;
        if (!captured) return false;
        old_signal = std::signal(SIGXFSZ, SIG_IGN);
        if (old_signal == SIG_ERR) return false;
        auto next = original;
        next.rlim_cur = 4608;
        limited = ::setrlimit(RLIMIT_FSIZE, &next) == 0;
        return limited;
    }
    bool Restore() {
        if (!limited) return true;
        if (::setrlimit(RLIMIT_FSIZE, &original) != 0) return false;
        limited = false;
        return true;
    }
    ~FileSizeLimit() {
        if (limited) (void)::setrlimit(RLIMIT_FSIZE, &original);
        if (old_signal != SIG_ERR) (void)std::signal(SIGXFSZ, old_signal);
    }
};
#endif

#if defined(WORLDLOOM_WAL_TEST_NATIVE_CLOSE_WRAP) && !defined(_WIN32)
void NativeCloseFailure(const std::vector<u8>& expected) {
    const std::array<u8, 6> marker{0x55, 0, 0xff, 0x12, 0x34, 0x78};
    {
        std::ofstream file("retry-close-target.marker", std::ios::binary);
        file.write(reinterpret_cast<const char*>(marker.data()), marker.size());
    }
    const std::vector<u8> marker_bytes(marker.begin(), marker.end());
    Check(Read("retry-close-target.marker") == marker_bytes, "close marker fixture bytes");

    WalFinalizationReceipt receipt;
    WalWriter closing(&receipt);
    Check(closing.Open("retry-close.wal", true) == ErrorCode::SUCCESS, "close real file open");
    Queue(closing);
    const unsigned int closes_before = native_close_calls;
#if defined(WORLDLOOM_WAL_TEST_SYSCALL_WRAP)
    const unsigned int writes_before = native_writes;
    const unsigned int syncs_before = native_syncs;
#endif
    fail_next_close = true;
    const auto error = closing.Finish();
    const int reported_errno = errno;
    Check(error == ErrorCode::ERR_WAL_CLOSE_FAILED && reported_errno == EIO,
        "native close boundary reports injected EIO after real close");
    Check(close_injections == 1 && injected_real_close_result == 0 &&
        native_close_calls == closes_before + 1 && failed_closed_fd >= 0,
        "exactly one valid writer fd actually closed before injected failure");
    Check(!closing.IsOpen() && closing.GetConfirmedOffset() == 8192 &&
        receipt.last_error == ErrorCode::ERR_WAL_CLOSE_FAILED && receipt.closed &&
        receipt.confirmed_offset == 8192 && receipt.unconfirmed_bytes == 0 && !receipt.discarded_unconfirmed,
        "close failure retains confirmed bytes and zero pending closed receipt");
#if defined(WORLDLOOM_WAL_TEST_SYSCALL_WRAP)
    Check(native_writes > writes_before && native_syncs > syncs_before,
        "close failure followed real native writes and synchronization");
#endif

    // 单线程夹具立即打开自有文件，核实际复用了刚释放的描述符整数。
    keeper_fd = ::open("retry-close-keeper.bin", O_CREAT | O_TRUNC | O_RDWR, 0600);
    Check(keeper_fd >= 0 && keeper_fd == failed_closed_fd, "keeper actually reuses released writer fd");
    const std::array<u8, 5> keeper_bytes{0x89, 0, 0xfe, 0x31, 0x72};
    Check(keeper_fd >= 0 && ::write(keeper_fd, keeper_bytes.data(), keeper_bytes.size()) ==
        static_cast<ssize_t>(keeper_bytes.size()) && ::fsync(keeper_fd) == 0,
        "keeper real bytes written and synchronized");
    const auto keeper_intact = [&]() {
        std::array<u8, 5> observed{};
        return keeper_fd >= 0 && ::fcntl(keeper_fd, F_GETFD) >= 0 &&
            ::pread(keeper_fd, observed.data(), observed.size(), 0) == static_cast<ssize_t>(observed.size()) &&
            observed == keeper_bytes;
    };
    const unsigned int protected_closes = native_close_calls;
    Check(closing.Finish() == ErrorCode::ERR_WAL_CLOSE_FAILED &&
        closing.Close() == ErrorCode::ERR_WAL_CLOSE_FAILED && native_close_calls == protected_closes &&
        protected_keeper_close_calls == 0 && keeper_intact(),
        "repeat finish and close preserve failure without touching reused keeper fd");
    Check(closing.Open("retry-close-target.marker", true) == ErrorCode::ERR_WAL_CLOSE_FAILED &&
        Read("retry-close-target.marker") == marker_bytes && native_close_calls == protected_closes &&
        protected_keeper_close_calls == 0 && keeper_intact(),
        "failed lifecycle open preserves marker and reused keeper fd");
    const auto abandoned = closing.Abandon();
    Check(abandoned.last_error == ErrorCode::ERR_WAL_CLOSE_FAILED && abandoned.closed &&
        abandoned.confirmed_offset == 8192 && abandoned.unconfirmed_bytes == 0 &&
        !abandoned.discarded_unconfirmed && receipt.last_error == abandoned.last_error &&
        native_close_calls == protected_closes && protected_keeper_close_calls == 0 && keeper_intact(),
        "abandon retains close error receipt without closing reused keeper fd");
    Check(closing.Open("retry-close-next.wal", true) == ErrorCode::SUCCESS &&
        closing.IsOpen() && closing.GetConfirmedOffset() == 0 && keeper_intact(),
        "abandon allows explicit new writer lifecycle while keeper remains owned");
    Queue(closing);
    Check(closing.Finish() == ErrorCode::SUCCESS && protected_keeper_close_calls == 0 && keeper_intact(),
        "new lifecycle real sync and close cannot dispose keeper");
    CheckRestored("retry-close.wal", expected);
    CheckRestored("retry-close-next.wal", expected);
    Check(Read("retry-close-target.marker") == marker_bytes && keeper_intact() &&
        abandoned.last_error == ErrorCode::ERR_WAL_CLOSE_FAILED &&
        receipt.last_error == ErrorCode::SUCCESS && receipt.closed && receipt.confirmed_offset == 8192,
        "old close receipt copy and marker survive new successful lifecycle");
    std::printf("native_close_boundary injected=%u actual_close=%d error=%d closed_fd=%d keeper_fd=%d "
        "confirmed=%llu pending=%llu protected_keeper_closes=%u\n", close_injections,
        injected_real_close_result, reported_errno, failed_closed_fd, keeper_fd,
        static_cast<unsigned long long>(abandoned.confirmed_offset),
        static_cast<unsigned long long>(abandoned.unconfirmed_bytes), protected_keeper_close_calls);
    const int owned_keeper = keeper_fd;
    keeper_fd = -1;
    Check(owned_keeper >= 0 && ::close(owned_keeper) == 0, "fixture owner explicitly closes its keeper");
}
#endif

void Run() {
    WalWriter control;
    Check(control.Open("retry-control.wal", true) == ErrorCode::SUCCESS, "control real file open");
    Queue(control);
    Check(control.Flush() == ErrorCode::SUCCESS, "control native flush");
    (void)control.Close();
    const auto expected = Read("retry-control.wal");
    Check(expected.size() == 8192, "independent complete control bytes");
    CheckRestored("retry-control.wal", expected);

#if !defined(_WIN32)
    WalWriter writer;
    Check(writer.Open("retry-partial.wal", true) == ErrorCode::SUCCESS, "partial real file open");
    Queue(writer);
    FileSizeLimit limit;
    const bool limited = limit.Apply();
    Check(limited, "native RLIMIT_FSIZE fixture established");
    if (limited) {
        const auto partial_error = writer.Flush();
        const auto partial_errno = errno;
        Check(partial_error == ErrorCode::ERR_WAL_WRITE_FAILED && partial_errno == EFBIG,
            "native partial write then actual EFBIG reported");
        std::printf("native partial errno=%d logical=%llu disk=%llu\n", partial_errno,
            static_cast<unsigned long long>(writer.GetFileOffset()),
            static_cast<unsigned long long>(std::filesystem::file_size("retry-partial.wal")));
        Check(std::filesystem::file_size("retry-partial.wal") == 4608,
            "real disk contains first frame plus partial second frame");
        Check(writer.GetFileOffset() == 8192, "partial write retains entire pending logical range");
        (void)writer.Close();
        Check(writer.GetFileOffset() == 8192, "failed close preserves pending range for recovery");
        Check(limit.Restore(), "native size limit restored before retry");
        Check(writer.Flush() == ErrorCode::SUCCESS, "same owner flush succeeds after actual failure removed");
        (void)writer.Close();
        CheckRestored("retry-partial.wal", expected);
    }
#endif

#if defined(WORLDLOOM_WAL_TEST_SYSCALL_WRAP)
    WalWriter interrupted;
    Check(interrupted.Open("retry-interrupted.wal", true) == ErrorCode::SUCCESS, "interrupted real file open");
    Queue(interrupted);
    native_writes = native_syncs = 0;
    interrupt_write = interrupt_sync = true;
    Check(interrupted.Flush() == ErrorCode::SUCCESS, "EINTR write and sync boundaries retry in one flush");
    Check(interrupted_writes == 1 && interrupted_syncs == 1 && native_writes > 0 && native_syncs > 0,
        "each interruption exercised once then real native write and sync completed");
    (void)interrupted.Close();
    CheckRestored("retry-interrupted.wal", expected);
#endif

#if defined(WORLDLOOM_WAL_TEST_NATIVE_CLOSE_WRAP) && !defined(_WIN32)
    NativeCloseFailure(expected);
#endif
}
}

int main() {
    try { Run(); }
    catch (const std::exception& error) {
        ++failures;
        std::fprintf(stderr, "FAIL fixture exception: %s\n", error.what());
    }
    std::printf("WAL retry checks=%u failures=%u\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
