// 只链接 worldloom::core，以真实文件和系统句柄验证公共持久化工具。
#include <worldloom/core/file_persistence.hpp>

#include <cassert>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <stdexcept>
#include <type_traits>
#include <vector>
#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <sys/wait.h>
#endif

namespace {
using namespace worldloom::core;

const std::filesystem::path kRoot = "file-persistence-contract";
struct Receipt {
    ErrorCode error_code = ErrorCode::SUCCESS;
    bool lock_acquired = false;
    bool lock_released = false;
};
using Scope = PersistenceLockScope<Receipt>;
static_assert(!std::is_copy_constructible_v<Scope> && !std::is_move_constructible_v<Scope>);
static_assert(!std::is_copy_constructible_v<ScopedExclusiveLock>);

std::vector<u8> ReadBytes(const std::string& path) {
    std::ifstream stream(path, std::ios::binary);
    assert(stream.is_open());
    return {std::istreambuf_iterator<char>(stream), std::istreambuf_iterator<char>()};
}

void TestSystemLockLifetimeAndDiagnosticBytes() {
    const std::string path = (kRoot / "lifetime.lock").string();
    assert(!AcquireExclusiveLock(""));
    assert(AcquireExclusiveLock(path));
    assert(!AcquireExclusiveLock(path));
    assert(ReleaseExclusiveLock(path));
    const auto bytes = ReadBytes(path);
    assert(bytes.size() == 24);
    assert(bytes[16] == 'L' && bytes[17] == 'K' && bytes[18] == '1' && bytes[19] == '3');
    assert(ReleaseExclusiveLock(path));
    { ScopedExclusiveLock scope(path);
      assert(scope.Acquired() && !AcquireExclusiveLock(path)); }
    assert(AcquireExclusiveLock(path));
    assert(ReleaseExclusiveLock(path));
    assert(std::filesystem::exists(path));
}

void TestExplicitAndExceptionalReleaseExactlyOnce() {
    const std::string path = (kRoot / "callback.lock").string();
    for (int mode = 0; mode < 4; ++mode) {
        int acquire_calls = 0;
        int release_calls = 0;
        PersistenceLockCallback acquire = [&](const std::string& lock, std::string*) {
            ++acquire_calls;
            return AcquireExclusiveLock(lock);
        };
        PersistenceLockCallback release = [&](const std::string& lock, std::string*) {
            ++release_calls;
            assert(ReleaseExclusiveLock(lock));
            if (mode == 2) throw std::runtime_error("释放确认异常");
            return mode != 1;
        };
        Receipt receipt;
        if (mode == 1) receipt.error_code = ErrorCode::ERR_WORLD_PERSISTENCE_SYNC_FAILED;
        try {
            Scope scope;
            scope.lock_path = path;
            scope.acquire = &acquire;
            scope.release = &release;
            assert(scope.Acquire(&receipt));
            // 获取已经持有的锁不重复调用回调。
            assert(scope.Acquire(&receipt) && acquire_calls == 1);
            if (mode == 3) throw std::runtime_error("主体异常");
            scope.Release(&receipt);
            scope.Release(&receipt);
            assert(!scope.owned);
        } catch (const std::runtime_error&) { assert(mode == 3); }
        assert(acquire_calls == 1 && release_calls == 1);
        assert(receipt.lock_acquired);
        if (mode < 3) {
            assert(receipt.lock_released == (mode == 0));
            assert(receipt.error_code == (mode == 0 ? ErrorCode::SUCCESS
                : mode == 1 ? ErrorCode::ERR_WORLD_PERSISTENCE_SYNC_FAILED
                : ErrorCode::ERR_WORLD_PACKAGE_INSTALL_LOCK_RELEASE_FAILED));
        }
        assert(AcquireExclusiveLock(path));
        assert(ReleaseExclusiveLock(path));
    }
    // 析构释放的回调异常也必须被吞掉，且不重试回调。
    int calls = 0;
    PersistenceLockCallback release = [&](const std::string& lock, std::string*) -> bool {
        ++calls;
        assert(ReleaseExclusiveLock(lock));
        throw std::runtime_error("析构释放异常");
    };
    Receipt receipt;
    { Scope scope; scope.lock_path = path; scope.release = &release;
      assert(scope.Acquire(&receipt)); }
    assert(calls == 1 && AcquireExclusiveLock(path));
    assert(ReleaseExclusiveLock(path));
}

void TestAcquireFailureDoesNotReleaseAnotherOwner() {
    const std::string path = (kRoot / "busy.lock").string();
    ScopedExclusiveLock held(path);
    assert(held.Acquired());
    int releases = 0;
    PersistenceLockCallback release = [&](const std::string&, std::string*) {
        ++releases; return true;
    };
    Receipt receipt;
    { Scope busy; busy.lock_path = path; busy.release = &release;
      assert(!busy.Acquire(&receipt)); busy.Release(&receipt); }
    assert(!receipt.lock_acquired && !receipt.lock_released && releases == 0);
    assert(!AcquireExclusiveLock(path));
    PersistenceLockCallback acquire = [](const std::string&, std::string*) -> bool {
        throw std::runtime_error("获取异常");
    };
    { Scope failed; failed.lock_path = path; failed.acquire = &acquire; failed.release = &release;
      assert(!failed.Acquire(&receipt)); }
    assert(releases == 0 && receipt.error_code ==
           ErrorCode::ERR_WORLD_PACKAGE_INSTALL_LOCK_ACQUIRE_FAILED);
}

void TestAtomicWriterAndExceptionCleanup() {
    const std::string path = (kRoot / "atomic.bin").string();
    const std::vector<u8> original{1, 2, 3};
    const auto write_original = [&](std::ostream& stream) {
        stream.write(reinterpret_cast<const char*>(original.data()), original.size());
        return stream.good();
    };
    auto result = WriteFileAtomically(path, write_original, ErrorCode::ERR_WAL_WRITE_FAILED);
    assert(result.error_code == ErrorCode::SUCCESS && result.written && result.synced_file);
    assert(result.replaced && result.synced_dir && ReadBytes(path) == original);
    for (bool throws : {false, true}) {
        result = WriteFileAtomically(path, [throws](std::ostream& stream) -> bool {
            stream << "partial";
            if (throws) throw std::runtime_error("写入中断");
            return false;
        }, ErrorCode::ERR_WAL_WRITE_FAILED);
        assert(result.error_code == ErrorCode::ERR_WAL_WRITE_FAILED);
        assert(!result.written && !result.synced_file && !result.replaced && !result.synced_dir);
        assert(ReadBytes(path) == original && !std::filesystem::exists(path + ".tmp"));
    }
    assert(!SyncFileDescriptor(-1));
    std::string error;
    assert(!SyncFileSync((kRoot / "missing.bin").string(), &error) && !error.empty());
    assert(!SyncDirectory((kRoot / "missing-directory").string()));
    assert(!AtomicReplaceFile((kRoot / "missing.tmp").string(), path));
    assert(ReadBytes(path) == original);
}

void RunLockProbe(const std::string& executable, bool locked) {
#if defined(_WIN32)
    const std::filesystem::path native(executable);
    std::wstring command = L"\"" + native.wstring() + L"\" " +
        (locked ? L"probe-locked" : L"probe-free");
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION process{};
    assert(::CreateProcessW(native.c_str(), command.data(), nullptr, nullptr, FALSE,
        CREATE_NO_WINDOW, nullptr, nullptr, &startup, &process));
    assert(::WaitForSingleObject(process.hProcess, 10000) == WAIT_OBJECT_0);
    DWORD code = 1;
    assert(::GetExitCodeProcess(process.hProcess, &code) && code == 0);
    assert(::CloseHandle(process.hThread) && ::CloseHandle(process.hProcess));
#else
    const auto child = ::fork();
    assert(child >= 0);
    if (child == 0) {
        // exec 重新创建注册表，确保检查的是操作系统锁而非父进程的内存登记。
        ::execl(executable.c_str(), executable.c_str(),
            locked ? "probe-locked" : "probe-free", static_cast<char*>(nullptr));
        ::_exit(127);
    }
    int status = 0;
    assert(::waitpid(child, &status, 0) == child);
    assert(WIFEXITED(status) && WEXITSTATUS(status) == 0);
#endif
}

void TestSeparateProcessMutualExclusion(const std::string& executable) {
    const std::string path = (kRoot / "process.lock").string();
    assert(AcquireExclusiveLock(path));
    RunLockProbe(executable, true);
    assert(ReleaseExclusiveLock(path));
    RunLockProbe(executable, false);
}
} // namespace

int main(int argc, char** argv) {
    if (argc > 1) {
        const bool acquired = AcquireExclusiveLock((kRoot / "process.lock").string());
        if (acquired) assert(ReleaseExclusiveLock((kRoot / "process.lock").string()));
        return acquired == (std::string(argv[1]) == "probe-free") ? 0 : 1;
    }
    std::filesystem::remove_all(kRoot);
    std::filesystem::create_directory(kRoot);
    TestSystemLockLifetimeAndDiagnosticBytes();
    TestExplicitAndExceptionalReleaseExactlyOnce();
    TestAcquireFailureDoesNotReleaseAnotherOwner();
    TestAtomicWriterAndExceptionCleanup();
    TestSeparateProcessMutualExclusion(std::filesystem::absolute(argv[0]).string());
    std::filesystem::remove_all(kRoot);
    std::cout << "Core file persistence contracts passed.\n";
}
