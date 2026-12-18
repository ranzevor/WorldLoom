#include <worldloom/core/file_persistence.hpp>

#include <array>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#if defined(_WIN32)
#include <fcntl.h>
#include <io.h>
#include <sys/stat.h>
#else
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif
#if defined(_MSC_VER) && defined(_DEBUG)
#include <crtdbg.h>
#include <cstdlib>
#endif

namespace {
int checks = 0;
int failures = 0;
const char* stage = "initial";
void Check(bool condition, const char* name) {
    ++checks;
    if (!condition) { ++failures; std::fprintf(stderr, "core sync regression failed: %s\n", name); }
}
int CloseFd(int fd) {
#if defined(_WIN32)
    return ::_close(fd);
#else
    return ::close(fd);
#endif
}
int WriteBytes(int fd, const char* bytes, size_t count) {
#if defined(_WIN32)
    return ::_write(fd, bytes, static_cast<unsigned int>(count));
#else
    return static_cast<int>(::write(fd, bytes, count));
#endif
}
void Run() {
    using worldloom::core::SyncFileDescriptor;
    Check(!SyncFileDescriptor(-1), "negative descriptor rejected");
    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    const auto filepath = (std::filesystem::current_path() / ("worldloom-core-sync-" + std::to_string(stamp) + ".bin")).string();
#if defined(_WIN32)
    const int fd = ::_open(filepath.c_str(), _O_CREAT | _O_EXCL | _O_RDWR | _O_BINARY, _S_IREAD | _S_IWRITE);
#else
    const int fd = ::open(filepath.c_str(), O_CREAT | O_EXCL | O_RDWR, 0600);
#endif
    Check(fd >= 0, "ordinary exclusive file opened");
    if (fd < 0) return;
    const std::array<char, 8> bytes{11, 22, 33, 44, 55, 66, 77, 88};
    Check(WriteBytes(fd, bytes.data(), bytes.size()) == static_cast<int>(bytes.size()), "ordinary file nonempty write");
    stage = "ordinary-sync";
    Check(SyncFileDescriptor(fd), "ordinary file sync");
    Check(WriteBytes(fd, bytes.data(), bytes.size()) == static_cast<int>(bytes.size()), "sync retains descriptor ownership");
    Check(SyncFileDescriptor(fd), "ordinary repeated sync");
    Check(CloseFd(fd) == 0, "caller closes borrowed descriptor");
    std::array<char, 16> actual{};
    { std::ifstream stream(filepath, std::ios::binary); stream.read(actual.data(), actual.size()); }
    Check(std::filesystem::file_size(filepath) == actual.size() &&
          std::memcmp(actual.data(), bytes.data(), bytes.size()) == 0 &&
          std::memcmp(actual.data() + bytes.size(), bytes.data(), bytes.size()) == 0, "ordinary persisted byte content");
    Check(std::filesystem::remove(filepath), "ordinary fixture removed by owner");
#if defined(_WIN32)
    const int failing = ::_open("NUL", _O_RDWR | _O_BINARY);
#else
    const int failing = ::open("/dev/full", O_RDWR);
#endif
    Check(failing >= 0, "live failure-device descriptor opened");
    if (failing < 0) return;
#if defined(_WIN32)
    Check(WriteBytes(failing, bytes.data(), bytes.size()) == static_cast<int>(bytes.size()), "NUL nonempty write before sync");
#endif
    stage = "live-device-sync";
    std::fprintf(stderr, "CORE_SYNC_ENTER stage=%s fd=%d completed_checks=%d\n", stage, failing, checks);
    std::fflush(stderr);
    Check(!SyncFileDescriptor(failing), "live device sync returns failure");
    Check(CloseFd(failing) == 0, "failure leaves live descriptor to caller");
}
} // namespace

int main() {
#if defined(_MSC_VER) && defined(_DEBUG)
    _CrtSetReportMode(_CRT_ASSERT, _CRTDBG_MODE_FILE);
    _CrtSetReportFile(_CRT_ASSERT, _CRTDBG_FILE_STDERR);
    _CrtSetReportHook([](int type, char* message, int*) -> int {
        std::fprintf(stderr, "CORE_SYNC_CRT type=%d stage=%s completed_checks=%d message=%s\n", type, stage, checks, message);
        std::fflush(stderr);
        std::_Exit(87);
    });
#endif
    Run();
    std::printf("core sync regression checks=%d failures=%d\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
