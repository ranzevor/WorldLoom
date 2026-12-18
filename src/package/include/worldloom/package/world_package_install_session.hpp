#pragma once

// DS3 契约 13：包安装/卸载会话。
// WPR1 是"清单"（发布描述），WLR1 是"清单 + 内容字节"的单文件安装单元；
// 本契约把 WLR1 变成"文件系统上的安装状态"——一个安装根目录 + 一个索引文件
// + 每个已安装包一个子目录（子目录内嵌一份 bundle 副本）。
//
// 布局：
//   <root>/
//     .install-index                                索引文件（WIN1，见下）
//     package_<id>_v<major>.<minor>.<patch>/
//       bundle.wlr1                                 该包安装时所用 bundle 副本
//
// 与 LLD-M03 的字节级 VFS（mmap / LZ4 / Zstd 流式管道 / 4096 槽位路径哈希表）
// 是两条独立接口：两者不共享字节布局、不共享错误码、不共享内存模型。
//
// 失败模式：
//   - Install 阶段 3（子目录 + bundle 副本）中途失败：
//     逆序清理本次创建的全部子目录，包括包保存失败的当前目录；
//     已存在的未索引目标拒绝且保留，索引以持锁刷新后的状态为基线。
//     若回滚过程中再次失败返回 ERR_WORLD_PACKAGE_INSTALL_SESSION_ROLLBACK_FAILED。
//   - Install 阶段 4（索引写回）在替换前失败：逆序删除本次调用新建的全部子目录 +
//     内存索引回到阶段 3 前的快照；回滚失败返回 ROLLBACK_FAILED。
//     索引已替换但同步或释放锁确认失败时，保留新索引与包文件并返回原错误。
//   - Uninstall 阶段 2（子目录删除）失败：磁盘与内存索引都未改动，直接返回原错误码。
//   - Uninstall 阶段 3（索引写回）在替换前失败：子目录保持已删除状态；内存索引恢复到
//     阶段 2 前的快照（与磁盘索引一致），下一次 LoadBundle 会因目录缺失而失败；
//     宿主可通过再次调用 Uninstall 触发重新写回。
//   - Uninstall / 引用计数在索引替换后失败：内存保留与可见磁盘索引一致的新值。
// 引用计数由宿主显式维护；安装会话协调文件锁、临时文件恢复与索引同步。

#include <worldloom/core/error_codes.hpp>
#include <worldloom/core/types.hpp>
#include <worldloom/package/world_package_installable_bundle.hpp>
#include <worldloom/package/world_package_lock.hpp>
#include <worldloom/package/world_package_persistence_utils.hpp>
#include <worldloom/package/world_package_release.hpp>

#include <algorithm>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <span>
#include <string>
#include <system_error>
#include <type_traits>
#include <utility>
#include <vector>

namespace worldloom::package {

using namespace worldloom::core;

// WIN1 索引格式常量。
inline constexpr u32 kWorldPackageInstallSessionMagic = 0x314E4957u; // 小端字节为 "WIN1"
inline constexpr u32 kWorldPackageInstallSessionSchemaVersion = 2;
inline constexpr std::size_t kWorldPackageInstallSessionIndexHeaderBytes = 24;
inline constexpr std::size_t kWorldPackageInstallSessionEntryBytes = 28;
inline constexpr u32 kWorldPackageInstallSessionMaxRefCount = 64;

// 24 字节索引头：magic(4) + schema_version(4) + entry_count(4) +
// reserved(4) + index_fingerprint_lo(4) + index_fingerprint_hi(4)。
// u64 尾部在 x86-64 MSVC 下自然对齐为 24 字节；为保持紧凑，把指纹
// 拆成 u32 低 32 位与高 32 位两段存储。字节序列按小端逐字段写出。
struct WorldPackageInstallSessionIndexHeader {
    u32 magic = kWorldPackageInstallSessionMagic;
    u32 schema_version = kWorldPackageInstallSessionSchemaVersion;
    u32 entry_count = 0;
    u32 reserved = 0;
    u32 index_fingerprint_lo = 0;
    u32 index_fingerprint_hi = 0;
};

static_assert(sizeof(WorldPackageInstallSessionIndexHeader) == 24,
              "index header actual size");
static_assert(std::is_trivially_copyable_v<WorldPackageInstallSessionIndexHeader>);
static_assert(kWorldPackageInstallSessionIndexHeaderBytes == 24);
static_assert(kWorldPackageInstallSessionMagic == 0x314E4957u);

// 每条安装条目 28 字节：package_id(4) + major(4) + minor(4) + patch(4) +
// bundle_fingerprint_lo(4) + bundle_fingerprint_hi(4) + ref_count(4)。u64 尾部
// 在 x86-64 MSVC 下自然对齐为 32 字节；为保持紧凑，把指纹拆成 u32 低 32 位与
// 高 32 位两段存储。ref_count 由宿主显式通过 AcquireReference / ReleaseReference
// 维护，不由 WorldPackageLockResolver 自动填充。与 WorldPackageInstallableBundleEntry
// 同尺寸不同语义。
struct WorldPackageInstalledEntry {
    u32 package_id;
    u32 major;
    u32 minor;
    u32 patch;
    u32 bundle_fingerprint_lo;
    u32 bundle_fingerprint_hi;
    u32 ref_count = 0;

    WorldPackageInstalledEntry()
        : package_id(0), major(0), minor(0), patch(0),
          bundle_fingerprint_lo(0), bundle_fingerprint_hi(0), ref_count(0) {}

    [[nodiscard]] constexpr SemVerVersionPOD Version() const noexcept {
        return SemVerVersionPOD{major, minor, patch};
    }

    [[nodiscard]] u64 BundleFingerprint() const noexcept {
        return (static_cast<u64>(bundle_fingerprint_hi) << 32) |
               static_cast<u64>(bundle_fingerprint_lo);
    }

    void SetBundleFingerprint(u64 value) noexcept {
        bundle_fingerprint_lo = static_cast<u32>(value & 0xFFFFFFFFu);
        bundle_fingerprint_hi = static_cast<u32>((value >> 32) & 0xFFFFFFFFu);
    }

    // 子目录名：package_<id>_v<major>.<minor>.<patch>。
    // 与 world_package_release.hpp::CanonicalContentFileName 的
    // "package-<id>-<major>.<minor>.<patch>.bin" 命名精神一致，但字符集不同
    // （下划线 + v 前缀 + 无扩展名），避免与发布描述目录的 .bin 文件混淆。
    [[nodiscard]] std::string SubdirectoryName() const {
        // 分步追加并复制返回，允许调试容器代理分配失败向宿主传播；
        // 临时字符串相加可能进入标准库标记 noexcept 的移动构造。
        std::string result("package_");
        result.append(std::to_string(package_id)).append("_v");
        result.append(std::to_string(major)).append(".");
        result.append(std::to_string(minor)).append(".");
        result.append(std::to_string(patch));
        return std::string(result);
    }
};

static_assert(sizeof(WorldPackageInstalledEntry) == 28);
static_assert(std::is_trivially_copyable_v<WorldPackageInstalledEntry>);
static_assert(kWorldPackageInstallSessionEntryBytes == 28);

// 索引文件在内存中的形态：一个头 + 一个条目清单。
struct WorldPackageInstallSessionIndex {
    WorldPackageInstallSessionIndexHeader header{};
    std::vector<WorldPackageInstalledEntry> entries = std::vector<WorldPackageInstalledEntry>(0);
};

class WorldPackageInstallSessionCodec {
public:
    [[nodiscard]] static ErrorCode Encode(
        const WorldPackageInstallSessionIndex& index,
        std::vector<u8>* output,
        std::string* error_message = nullptr
    );

    [[nodiscard]] static ErrorCode Decode(
        std::span<const u8> input,
        WorldPackageInstallSessionIndex* output,
        std::string* error_message = nullptr
    );

private:
    class ByteReader {
    public:
        explicit ByteReader(std::span<const u8> input) : input_(input) {}

        [[nodiscard]] bool ReadU32(u32* value) {
            if (value == nullptr || !Ensure(4)) return false;
            u32 result = 0;
            for (unsigned int shift = 0; shift < 32; shift += 8) {
                result |= static_cast<u32>(input_[offset_++]) << shift;
            }
            *value = result;
            return true;
        }

        [[nodiscard]] bool ReadU64(u64* value) {
            if (value == nullptr || !Ensure(8)) return false;
            u64 result = 0;
            for (unsigned int shift = 0; shift < 64; shift += 8) {
                result |= static_cast<u64>(input_[offset_++]) << shift;
            }
            *value = result;
            return true;
        }

    private:
        [[nodiscard]] bool Ensure(std::size_t bytes) const noexcept {
            return bytes <= input_.size() - offset_;
        }

        std::span<const u8> input_;
        std::size_t offset_ = 0;
    };

    [[nodiscard]] static ErrorCode Fail(
        ErrorCode code,
        const char* reason,
        std::string* error_message
    );
};

struct WorldPackageInstallSessionPersistReceipt {
    ErrorCode error_code = ErrorCode::SUCCESS;
    u64 bytes = 0;
    bool encoded = false;
    bool written = false;
    bool replaced = false;
    bool synced_file = false;
    bool synced_dir = false;
    // 跨进程文件锁状态。
    bool lock_acquired = false;   // 保存前 AcquireExclusiveLock 成功
    bool lock_released = false;   // 保存后 ReleaseExclusiveLock 成功（含异常路径）
    bool recovered      = false;  // 保存回执中保持 false。

    // 沿用 DS3-PACK-12 约定：Succeeded 只短路编码/写入/替换三步；
    // 宿主通过字段组合定位同步 / 锁 / 恢复阶段的失败模式。
    [[nodiscard]] bool Succeeded() const noexcept {
        return error_code == ErrorCode::SUCCESS && encoded && written && replaced;
    }
};

// 文件持久化使用基础层公共临时文件替换流程，保留 WIN1 索引边界。
class WorldPackageInstallSessionStore {
public:
    // 三个可选注入点。
    using ReplaceCallback = worldloom::core::FileReplaceCallback;
    using FlushCallback = worldloom::core::PersistenceFlushCallback;
    using DirectorySyncCallback = worldloom::core::PersistenceDirectorySyncCallback;
    // 跨进程锁注入点。
    using LockAcquireCallback = worldloom::core::PersistenceLockCallback;
    using LockReleaseCallback = worldloom::core::PersistenceLockCallback;

    // 显式释放填写回执，意外异常由基础层作用域自动清理。
    using LockScope = worldloom::core::PersistenceLockScope<WorldPackageInstallSessionPersistReceipt>;

    [[nodiscard]] static WorldPackageInstallSessionPersistReceipt SaveToFile(
        const WorldPackageInstallSessionIndex& index,
        const std::string& path,
        std::vector<u8>* encoded_output = nullptr,
        const ReplaceCallback& replace_callback = {},
        const FlushCallback& flush_callback = {},
        const DirectorySyncCallback& dir_sync_callback = {},
        const LockAcquireCallback& lock_acquire_callback = {},
        const LockReleaseCallback& lock_release_callback = {}
    );

    [[nodiscard]] static ErrorCode LoadFromFile(
        const std::string& path,
        WorldPackageInstallSessionIndex* output,
        std::string* error_message = nullptr
    );

private:
    [[nodiscard]] static ErrorCode LoadFromFileImpl(
        const std::string& path,
        WorldPackageInstallSessionIndex* output,
        std::string* error_message,
        bool recover
    );

};

// 仅作用于会话索引写回；默认空回调继续使用 Store 的真实系统操作。
// 宿主可复用 Store 的既有注入点验证替换前后失败，包文件保存和索引读取不受影响。
struct WorldPackageInstallSessionIndexPersistenceCallbacks {
    WorldPackageInstallSessionStore::ReplaceCallback replace;
    WorldPackageInstallSessionStore::FlushCallback flush;
    WorldPackageInstallSessionStore::DirectorySyncCallback sync_directory;
    WorldPackageInstallSessionStore::LockAcquireCallback acquire_lock;
    WorldPackageInstallSessionStore::LockReleaseCallback release_lock;
};

// 在同一安装锁内报告引用修改；applied 标记索引替换，刷盘与锁释放分别记录。
// 未读到条目时 count_known=false；拒绝或替换前失败保持 count_after=count_before。
struct WorldPackageInstallReferenceReceipt {
    ErrorCode error_code = ErrorCode::SUCCESS;
    bool count_known = false;
    bool applied = false;
    u32 count_before = 0;
    u32 count_after = 0;
    [[nodiscard]] bool Succeeded() const noexcept { return error_code == ErrorCode::SUCCESS; }
};

// 安装/卸载会话：安装根目录 + 索引文件的进程内句柄。
// 以索引回执 replaced 区分可见状态与耐久性确认；错误不必然代表索引未改动。
class WorldPackageInstallSession {
public:
    // 默认构造：Root() 为空字符串，index_ 为空索引；用于 OpenOrCreate 的输出参数
    // 场景，避免 OpenOrCreate 失败时输出参数保持未初始化。宿主必须在使用其他
    // 成员前检查 OpenOrCreate 返回值。
    WorldPackageInstallSession() = default;

    static ErrorCode OpenOrCreate(
        const std::string& root,
        WorldPackageInstallSession* output,
        std::string* error_message = nullptr
    );

    [[nodiscard]] const std::string& Root() const noexcept { return root_; }

    [[nodiscard]] ErrorCode Install(
        const WorldPackageInstallableBundle& bundle,
        std::string* error_message = nullptr,
        const WorldPackageInstallSessionIndexPersistenceCallbacks& index_persistence = {}
    );

    [[nodiscard]] ErrorCode Uninstall(
        u32 package_id,
        const SemVerVersionPOD& version,
        std::string* error_message = nullptr,
        const WorldPackageInstallSessionIndexPersistenceCallbacks& index_persistence = {}
    );

    [[nodiscard]] ErrorCode LoadBundle(
        u32 package_id,
        const SemVerVersionPOD& version,
        WorldPackageInstallableBundle* output,
        std::string* error_message = nullptr
    );

    [[nodiscard]] std::vector<WorldPackageInstalledEntry> ListInstalled() const {
        return index_.entries;
    }

    // 引用计数：宿主显式记账，不由 WorldPackageLockResolver 自动填充。
    // 命中且未溢出时 ref_count += 1 并写回磁盘索引；仅替换前失败回滚内存。
    // 旧错误码入口保持签名；需要区分已生效与确认失败时使用 WithReceipt。
    [[nodiscard]] ErrorCode AcquireReference(
        u32 package_id,
        const SemVerVersionPOD& version,
        std::string* error_message = nullptr,
        const WorldPackageInstallSessionIndexPersistenceCallbacks& index_persistence = {}
    );

    [[nodiscard]] WorldPackageInstallReferenceReceipt AcquireReferenceWithReceipt(
        u32 package_id,
        const SemVerVersionPOD& version,
        std::string* error_message = nullptr,
        const WorldPackageInstallSessionIndexPersistenceCallbacks& index_persistence = {}
    );

    [[nodiscard]] ErrorCode ReleaseReference(
        u32 package_id,
        const SemVerVersionPOD& version,
        std::string* error_message = nullptr,
        const WorldPackageInstallSessionIndexPersistenceCallbacks& index_persistence = {}
    );

    [[nodiscard]] WorldPackageInstallReferenceReceipt ReleaseReferenceWithReceipt(
        u32 package_id,
        const SemVerVersionPOD& version,
        std::string* error_message = nullptr,
        const WorldPackageInstallSessionIndexPersistenceCallbacks& index_persistence = {}
    );

private:
    static void SetReferenceExceptionMessage(std::string* error_message) noexcept;

    [[nodiscard]] ErrorCode AcquireReferenceImpl(
        u32 package_id,
        const SemVerVersionPOD& version,
        std::string* error_message,
        const WorldPackageInstallSessionIndexPersistenceCallbacks& index_persistence,
        WorldPackageInstallReferenceReceipt* result
    );

    [[nodiscard]] ErrorCode ReleaseReferenceImpl(
        u32 package_id,
        const SemVerVersionPOD& version,
        std::string* error_message,
        const WorldPackageInstallSessionIndexPersistenceCallbacks& index_persistence,
        WorldPackageInstallReferenceReceipt* result
    );

public:
    // 返回本实例最后刷新时的缓存计数；读取磁盘使用 ListInstalled。
    [[nodiscard]] u32 GetReferenceCount(
        u32 package_id,
        const SemVerVersionPOD& version
    ) const noexcept;

private:
    WorldPackageInstallSession(
        const std::string& root,
        const WorldPackageInstallSessionIndex& index
    );

    [[nodiscard]] std::string IndexPath() const { return root_ + "/.install-index"; }

    [[nodiscard]] std::string SessionLockPath() const { return root_ + "/.install-session.lock"; }

    [[nodiscard]] WorldPackageInstallSessionPersistReceipt PersistIndex(
        const WorldPackageInstallSessionIndexPersistenceCallbacks& callbacks
    );

    [[nodiscard]] ErrorCode RefreshIndex(std::string* error_message);

    [[nodiscard]] const WorldPackageInstalledEntry* FindEntry(
        u32 package_id,
        const SemVerVersionPOD& version
    ) const noexcept;

    [[nodiscard]] static ErrorCode Fail(
        ErrorCode code,
        const char* reason,
        std::string* error_message
    );

    struct PreparedInstallPath {
        std::filesystem::path directory;
        std::string bundle_path;
        PreparedInstallPath() : directory(worldloom::core::PlatformPath("")), bundle_path(0, '\0') {}
        PreparedInstallPath(const std::string& subdir, const std::string& file)
            : directory(worldloom::core::PlatformPath(subdir)), bundle_path(file) {}
        PreparedInstallPath(const PreparedInstallPath& source)
            : directory(source.directory), bundle_path(source.bundle_path) {}
        PreparedInstallPath(PreparedInstallPath&& source)
            : PreparedInstallPath(static_cast<const PreparedInstallPath&>(source)) {}
    };

    [[nodiscard]] static bool CreateInstallDirectory(const std::filesystem::path& path) noexcept;

    class OwnedInstallDirectories {
    public:
        explicit OwnedInstallDirectories(const std::vector<PreparedInstallPath>& paths) noexcept : paths_(paths) {}
        OwnedInstallDirectories(const OwnedInstallDirectories&) = delete;
        OwnedInstallDirectories& operator=(const OwnedInstallDirectories&) = delete;
        void Created() noexcept { ++created_; }
        void Committed() noexcept { created_ = 0; }
        [[nodiscard]] bool Rollback() noexcept {
            bool complete = true;
            while (created_ != 0) {
                const auto& path = paths_[--created_].directory;
                try {
                    std::error_code error;
                    std::filesystem::remove_all(path, error);
                    if (error) complete = false;
                } catch (...) { complete = false; }
            }
            return complete;
        }
        ~OwnedInstallDirectories() noexcept { (void)Rollback(); }
    private:
        const std::vector<PreparedInstallPath>& paths_;
        std::size_t created_ = 0;
    };

    [[nodiscard]] static ErrorCode InstallFailure(
        ErrorCode code, const char* reason, std::string* error_message
    ) noexcept;

    // 引用的公共记账路径。delta 必须是 +1 或 -1。
    // 内存 ref_count 先更新，再写回磁盘索引；仅替换前失败回滚到旧值。
    [[nodiscard]] ErrorCode AdjustReferenceCount(
        u32 package_id,
        const SemVerVersionPOD& version,
        i32 delta,
        std::string* error_message,
        const WorldPackageInstallSessionIndexPersistenceCallbacks& index_persistence,
        WorldPackageInstallReferenceReceipt* result
    );

    std::string root_ = std::string(0, '\0');
    WorldPackageInstallSessionIndex index_;
};

} // namespace worldloom::package
