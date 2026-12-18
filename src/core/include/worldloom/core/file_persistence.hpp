#pragma once

// 编码与日志追加由各模块处理，此处提供平台锁、同步和同目录替换阶段。

#include <worldloom/core/error_codes.hpp>
#include <worldloom/core/platform_paths.hpp>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <mutex>
#include <span>
#include <string>
#include <system_error>
#include <utility>

namespace worldloom::core {

// 借用调用方独占持有的有效CRT/POSIX描述符，不转交或关闭所有权。
// 返回系统同步结果；fd<0直接失败。
[[nodiscard]] bool SyncFileDescriptor(int fd) noexcept;

// 同步父目录：Windows 用可写目录句柄调用 FlushFileBuffers，POSIX 用 fsync(dir_fd)。
// 文件系统不支持或调用失败时返回 false，不能以目录枚举成功代替刷盘。
[[nodiscard]] bool SyncDirectory(const std::string& path) noexcept;

// 锁文件可以留在磁盘上；互斥由进程持有的系统句柄保证，进程退出时由系统释放。
// 不删除锁文件，避免删除后另一进程在同一路径上取得第二把锁。
namespace lock_detail {
using NativeHandle = std::uintptr_t;
struct Registry {
    std::mutex mutex;
    std::map<std::string, NativeHandle> owned;
};
[[nodiscard]] Registry& GetRegistry();
} // namespace lock_detail

// 非阻塞获取跨进程文件锁。锁文件保留 24 字节 owner 信息用于诊断，
// 但文件的存在与内容不作为互斥判据。
[[nodiscard]] bool AcquireExclusiveLock(const std::string& lock_path) noexcept;

// 释放本进程持有的句柄。文件继续存在；崩溃时系统也会释放句柄。
[[nodiscard]] bool ReleaseExclusiveLock(const std::string& lock_path) noexcept;

class ScopedExclusiveLock {
public:
    explicit ScopedExclusiveLock(const std::string& lock_path)
        : lock_path_(lock_path), owned_(AcquireExclusiveLock(lock_path_)) {}
    ScopedExclusiveLock(const ScopedExclusiveLock&) = delete;
    ScopedExclusiveLock& operator=(const ScopedExclusiveLock&) = delete;
    ~ScopedExclusiveLock() { if (owned_) (void)ReleaseExclusiveLock(lock_path_); }
    [[nodiscard]] bool Acquired() const noexcept { return owned_; }
private:
    std::string lock_path_ = std::string(0, '\0');
    bool owned_ = false;
};

// 回调签名与既有 Store 相同，空回调使用真实平台操作。
using FileReplaceCallback = std::function<bool(const std::string&, const std::string&)>;
using PersistenceFlushCallback = std::function<bool(std::string*)>;
using PersistenceDirectorySyncCallback = std::function<bool(const std::string&, std::string*)>;
using PersistenceLockCallback = std::function<bool(const std::string&, std::string*)>;

// 显式释放负责填写回执；意外异常由析构兜底。一次获取最多调用一次释放，
// 包括回调返回 false 或抛异常的情况，避免重试回调产生重复副作用。
template<class Receipt>
class PersistenceLockScope {
public:
    const PersistenceLockCallback* acquire = nullptr;
    const PersistenceLockCallback* release = nullptr;
    bool owned = false;
    bool released = false;
    std::string lock_path = std::string(0, '\0');

    PersistenceLockScope() = default;
    PersistenceLockScope(const PersistenceLockScope&) = delete;
    PersistenceLockScope& operator=(const PersistenceLockScope&) = delete;

    [[nodiscard]] bool Acquire(Receipt* receipt) noexcept {
        if (owned) {
            receipt->lock_acquired = true;
            return true;
        }
        bool ok = false;
        try {
            error_.clear();
            ok = acquire != nullptr && *acquire
                ? (*acquire)(lock_path, &error_) : AcquireExclusiveLock(lock_path);
        } catch (...) {}
        if (!ok) {
            receipt->error_code = ErrorCode::ERR_WORLD_PACKAGE_INSTALL_LOCK_ACQUIRE_FAILED;
            receipt->lock_acquired = false;
            return false;
        }
        owned = true;
        released = false;
        receipt->lock_acquired = true;
        return true;
    }

    void Release(Receipt* receipt) noexcept {
        if (!owned) return;
        ReleaseOnce();
        receipt->lock_released = released;
        if (!released && receipt->error_code == ErrorCode::SUCCESS) {
            receipt->error_code = ErrorCode::ERR_WORLD_PACKAGE_INSTALL_LOCK_RELEASE_FAILED;
        }
    }

    ~PersistenceLockScope() noexcept { if (owned) ReleaseOnce(); }

private:
    void ReleaseOnce() noexcept {
        owned = false;
        released = false;
        try {
            error_.clear();
            released = release != nullptr && *release
                ? (*release)(lock_path, &error_) : ReleaseExclusiveLock(lock_path);
        } catch (...) {}
    }
    // 诊断缓冲在拥有锁之前构造；释放原生锁不能因临时诊断分配失败而漏掉。
    std::string error_ = std::string(0, '\0');
};

[[nodiscard]] bool AtomicReplaceFile(
    const std::string& temporary_path, const std::string& destination_path
) noexcept;

namespace file_detail {
inline void SetSyncError(std::string* error_message, const char* message) noexcept {
    try { if (error_message != nullptr) *error_message = message; }
    catch (...) {}
}

// 只删除临时文件。替换已确认时解除清理，任何后续错误都不能删除目标。
class TemporaryFileCleanup {
public:
    explicit TemporaryFileCleanup(const std::string& path) : path_(path) {}
    TemporaryFileCleanup(const TemporaryFileCleanup&) = delete;
    TemporaryFileCleanup& operator=(const TemporaryFileCleanup&) = delete;
    void Replaced() noexcept { replaced_ = true; }
    ~TemporaryFileCleanup() noexcept {
        if (replaced_) return;
        try {
            std::error_code error;
            std::filesystem::remove(PlatformPath(path_), error);
        } catch (...) {}
    }
private:
    const std::string& path_;
    bool replaced_ = false;
};
} // namespace file_detail

// 保留既有 SyncFileSync 名字，供内核兼容入口与追加日志共同使用。
[[nodiscard]] bool SyncFileSync(
    const std::string& path, std::string* error_message
) noexcept;

[[nodiscard]] bool FlushPersistenceFile(
    const std::string& path, const PersistenceFlushCallback& callback
) noexcept;

[[nodiscard]] bool SyncPersistenceDirectory(
    const std::string& destination_path, const PersistenceDirectorySyncCallback& callback
) noexcept;

struct AtomicFileWriteResult {
    ErrorCode error_code = ErrorCode::SUCCESS;
    bool written = false;
    bool synced_file = false;
    bool replaced = false;
    bool synced_dir = false;
};

// writer 在临时文件已打开后执行，保留检查点编码/输出的既有时序。
// Store 自己持有外层锁；writer 返回 false 或抛异常均视为写入未确认。
template<class Writer>
[[nodiscard]] AtomicFileWriteResult WriteFileAtomically(
    const std::string& path, Writer&& writer, ErrorCode write_error,
    const FileReplaceCallback& replace_callback = {},
    const PersistenceFlushCallback& flush_callback = {},
    const PersistenceDirectorySyncCallback& dir_sync_callback = {}
) {
    AtomicFileWriteResult result;
    result.error_code = write_error;
    if (path.empty()) return result;
    try {
        const std::string temporary_path = path + ".tmp";
        std::error_code cleanup_error;
        std::filesystem::remove(PlatformPath(temporary_path), cleanup_error);
        if (cleanup_error) return result;
        file_detail::TemporaryFileCleanup cleanup(temporary_path);
        std::ofstream stream(PlatformPath(temporary_path), std::ios::binary | std::ios::trunc);
        if (!stream.is_open() || !writer(stream)) return result;
        stream.flush();
        if (!stream.good()) return result;
        stream.close();
        if (stream.fail()) return result;
        result.written = true;
        if (!FlushPersistenceFile(temporary_path, flush_callback)) {
            result.error_code = ErrorCode::ERR_WORLD_PERSISTENCE_SYNC_FAILED;
            return result;
        }
        result.synced_file = true;
        try {
            result.replaced = replace_callback
                ? replace_callback(temporary_path, path) : AtomicReplaceFile(temporary_path, path);
        } catch (...) { result.replaced = false; }
        if (!result.replaced) return result;
        cleanup.Replaced();
        if (!SyncPersistenceDirectory(path, dir_sync_callback)) {
            result.error_code = ErrorCode::ERR_WORLD_PERSISTENCE_SYNC_FAILED;
            return result;
        }
        result.synced_dir = true;
        result.error_code = ErrorCode::SUCCESS;
    } catch (...) {
        result.error_code = result.replaced
            ? ErrorCode::ERR_WORLD_PERSISTENCE_SYNC_FAILED : write_error;
    }
    return result;
}

// 包 Store 已经完成编码；公共阶段只传递原始字节，不改变任何格式。
template<class Receipt>
void PersistEncodedFile(
    std::span<const u8> encoded, const std::string& path, ErrorCode write_error,
    Receipt* receipt, const FileReplaceCallback& replace_callback,
    const PersistenceFlushCallback& flush_callback,
    const PersistenceDirectorySyncCallback& dir_sync_callback
) {
    const auto result = WriteFileAtomically(path,
        [encoded](std::ostream& stream) {
            if (!encoded.empty()) stream.write(reinterpret_cast<const char*>(encoded.data()),
                static_cast<std::streamsize>(encoded.size()));
            return stream.good();
        }, write_error, replace_callback, flush_callback, dir_sync_callback);
    receipt->error_code = result.error_code;
    receipt->written = result.written;
    receipt->synced_file = result.synced_file;
    receipt->replaced = result.replaced;
    receipt->synced_dir = result.synced_dir;
}

} // namespace worldloom::core
