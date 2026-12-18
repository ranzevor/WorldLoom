#pragma once

#include <worldloom/package/world_package_lock.hpp>
#include <worldloom/package/world_package_persistence_utils.hpp>
#include <worldloom/core/directory_entries.hpp>
#include <worldloom/core/platform_paths.hpp>

#include <algorithm>
#include <array>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <limits>
#include <span>
#include <string>
#include <system_error>
#include <vector>

namespace worldloom::package {

using worldloom::core::ErrorCode;

inline constexpr u32 kWorldPackageReleaseMagic = 0x31525057u; // 小端字节为 "WPR1"
inline constexpr u32 kWorldPackageReleaseSchemaVersion = 1;
inline constexpr std::size_t kWorldPackageReleaseHeaderBytes = 24;
inline constexpr u64 kWorldPackageReleaseMaxPayloadBytes = 1ull * 1024ull * 1024ull;

// 内容描述只把作者提供的不可变指纹和大小带入发布边界，不读取或打包内容本身。
struct WorldPackageReleaseContentDescriptor {
    u32 package_id = 0;
    SemVerVersionPOD version{};
    u64 content_fingerprint = 0;
    u64 content_size = 0;
};

// 发布条目保留锁定条目原值，并绑定对应包内容的作者指纹。
struct WorldPackageReleaseEntry {
    WorldPackageLockEntry lock_entry{};
    u64 content_fingerprint = 0;
    u64 content_size = 0;
};

// 这是发布审阅/安装前的元数据描述，不是可安装包、资产归档或线缆格式。
struct WorldPackageReleaseDocument {
    u32 schema_version = kWorldPackageReleaseSchemaVersion;
    u64 lock_fingerprint = 0;
    u64 release_fingerprint = 0;
    std::vector<WorldPackageReleaseEntry> entries = std::vector<WorldPackageReleaseEntry>(0);
};

// 发布描述清单采用固定的小端 FNV-1a 64 位摘要作为本地内容校验边界。
// 指纹用于核对读取内容与发布描述。
[[nodiscard]] inline u64 ComputeWorldPackageContentFingerprint(
    std::span<const u8> bytes
) noexcept {
    u64 hash = 0xCBF29CE484222325ull;
    for (const u8 byte : bytes) {
        hash = (hash ^ static_cast<u64>(byte)) * 0x100000001B3ull;
    }
    return hash;
}

// 宿主提供的内容片段只在本次加载调用期间借用；不会被发布文档保存。
struct WorldPackageContentBlob {
    u32 package_id = 0;
    SemVerVersionPOD version{};
    std::span<const u8> bytes;
};

// 加载器交付独立副本，调用方可在释放宿主输入后继续使用。
struct WorldPackageLoadedContent {
    u32 package_id = 0;
    SemVerVersionPOD version{};
    std::vector<u8> bytes = std::vector<u8>(0);
};

[[nodiscard]] inline u64 ComputeWorldPackageReleaseFingerprint(
    u64 lock_fingerprint,
    std::span<const WorldPackageReleaseEntry> entries
) noexcept {
    u64 hash = 0xCBF29CE484222325ull;
    const auto feed = [&hash](u8 value) {
        hash = (hash ^ static_cast<u64>(value)) * 0x100000001B3ull;
    };
    const auto feed_u32 = [&feed](u32 value) {
        for (unsigned int shift = 0; shift < 32; shift += 8) {
            feed(static_cast<u8>((value >> shift) & 0xFFu));
        }
    };
    const auto feed_u64 = [&feed](u64 value) {
        for (unsigned int shift = 0; shift < 64; shift += 8) {
            feed(static_cast<u8>((value >> shift) & 0xFFull));
        }
    };

    feed_u64(lock_fingerprint);
    feed_u64(static_cast<u64>(entries.size()));
    for (const WorldPackageReleaseEntry& entry : entries) {
        feed_u32(entry.lock_entry.package_id);
        feed_u32(entry.lock_entry.version.major);
        feed_u32(entry.lock_entry.version.minor);
        feed_u32(entry.lock_entry.version.patch);
        feed(static_cast<u8>(entry.lock_entry.role));
        feed_u64(entry.lock_entry.definition_version);
        feed_u64(entry.lock_entry.time_domain_version);
        feed_u64(entry.lock_entry.source_descriptor_fingerprint);
        feed_u64(entry.content_fingerprint);
        feed_u64(entry.content_size);
    }
    return hash;
}

class WorldPackageReleaseBuilder {
public:
    [[nodiscard]] static ErrorCode Build(
        std::span<const WorldPackageLockEntry> lock_entries,
        std::span<const WorldPackageReleaseContentDescriptor> content_descriptors,
        WorldPackageReleaseDocument* output,
        std::string* error_message = nullptr
    );

private:
    [[nodiscard]] static ErrorCode Fail(
        ErrorCode code,
        const char* message,
        std::string* error_message
    );
};

class WorldPackageReleaseCodec {
public:
    [[nodiscard]] static ErrorCode Encode(
        const WorldPackageReleaseDocument& document,
        std::vector<u8>* output,
        std::string* error_message = nullptr
    );

    [[nodiscard]] static ErrorCode Decode(
        std::span<const u8> input,
        WorldPackageReleaseDocument* output,
        std::string* error_message = nullptr
    );

private:
    class ByteWriter {
    public:
        std::vector<u8> bytes = std::vector<u8>(0);

        [[nodiscard]] bool PutU8(u8 value) {
            bytes.push_back(value);
            return true;
        }

        [[nodiscard]] bool PutU32(u32 value) {
            for (unsigned int shift = 0; shift < 32; shift += 8) {
                bytes.push_back(static_cast<u8>((value >> shift) & 0xFFu));
            }
            return true;
        }

        [[nodiscard]] bool PutU64(u64 value) {
            for (unsigned int shift = 0; shift < 64; shift += 8) {
                bytes.push_back(static_cast<u8>((value >> shift) & 0xFFull));
            }
            return true;
        }

        [[nodiscard]] bool PutBytes(std::span<const u8> input) {
            bytes.insert(bytes.end(), input.begin(), input.end());
            return true;
        }
    };

    class ByteReader {
    public:
        explicit ByteReader(std::span<const u8> input) : input_(input) {}

        [[nodiscard]] bool ReadU8(u8* value) {
            if (value == nullptr || !Ensure(1)) return false;
            *value = input_[offset_++];
            return true;
        }

        [[nodiscard]] bool ReadU32(u32* value) {
            if (value == nullptr || !Ensure(4)) return false;
            u32 result = 0;
            for (unsigned int shift = 0; shift < 32; shift += 8) {
                result |= static_cast<u32>(input_[offset_++]) << shift;
            }
            *value = result;
            return true;
        }

        [[nodiscard]] bool ReadVersion(SemVerVersionPOD* value) {
            // 紧凑成员按字节排列，先解码到对齐标量再整体赋值。
            u32 major = 0;
            u32 minor = 0;
            u32 patch = 0;
            if (value == nullptr || !ReadU32(&major) || !ReadU32(&minor) || !ReadU32(&patch)) {
                return false;
            }
            *value = SemVerVersionPOD{major, minor, patch};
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

        [[nodiscard]] bool ReadCount(std::size_t* count) {
            u64 encoded = 0;
            if (count == nullptr || !ReadU64(&encoded) ||
                encoded > kWorldPackageMaxManifests ||
                encoded > static_cast<u64>(std::numeric_limits<std::size_t>::max())) {
                return false;
            }
            *count = static_cast<std::size_t>(encoded);
            return true;
        }

        [[nodiscard]] bool Done() const noexcept { return offset_ == input_.size(); }

    private:
        [[nodiscard]] bool Ensure(std::size_t bytes) const noexcept {
            return bytes <= input_.size() - offset_;
        }

        std::span<const u8> input_;
        std::size_t offset_ = 0;
    };

    [[nodiscard]] static ErrorCode Fail(
        ErrorCode code,
        const char* message,
        std::string* error_message
    );

    [[nodiscard]] static u64 Checksum(std::span<const u8> bytes) noexcept;

    [[nodiscard]] static bool WriteEntry(
        const WorldPackageReleaseEntry& entry,
        ByteWriter* writer
    );

    [[nodiscard]] static bool ReadEntry(
        ByteReader* reader,
        WorldPackageReleaseEntry* entry
    );

    [[nodiscard]] static ErrorCode Validate(
        const WorldPackageReleaseDocument& document,
        std::string* error_message
    );
};

class WorldPackageReleaseContentLoader {
public:
    [[nodiscard]] static std::string CanonicalContentFileName(
        const WorldPackageReleaseEntry& entry
    );

    [[nodiscard]] static ErrorCode Load(
        const WorldPackageReleaseDocument& document,
        std::span<const WorldPackageContentBlob> blobs,
        std::vector<WorldPackageLoadedContent>* output,
        std::string* error_message = nullptr
    );

    [[nodiscard]] static ErrorCode LoadFromDirectory(
        const WorldPackageReleaseDocument& document,
        const std::string& directory,
        std::vector<WorldPackageLoadedContent>* output,
        std::string* error_message = nullptr
    );

private:
    [[nodiscard]] static ErrorCode Fail(
        ErrorCode code,
        const char* message,
        std::string* error_message
    );
};

struct WorldPackageReleasePersistReceipt {
    ErrorCode error_code = ErrorCode::SUCCESS;
    std::size_t bytes = 0;
    bool encoded = false;
    bool written = false;
    bool replaced = false;
    bool synced_file = false;   // fsync(tmp) 成功
    bool synced_dir = false;    // 目录 fsync 成功（仅在 replaced == true 后执行）
    // 跨进程文件锁状态。
    bool lock_acquired = false; // 保存前 AcquireExclusiveLock 成功
    bool lock_released = false; // 保存后 ReleaseExclusiveLock 成功（含异常路径）
    bool recovered     = false;  // 保存回执中保持 false。

    [[nodiscard]] bool Succeeded() const noexcept {
        return error_code == ErrorCode::SUCCESS && encoded && written && replaced;
    }
};

// WPR1 保存发布元数据，文件保存复用基础层的临时文件替换与同步流程。
// 读取时在文件锁内恢复可解码的残留 .tmp；资产安装使用安装会话。
class WorldPackageReleaseStore {
public:
    // 与 WorldPersistenceStore 一致的三个可选注入点。
    using ReplaceCallback = worldloom::core::FileReplaceCallback;
    using FlushCallback = worldloom::core::PersistenceFlushCallback;
    using DirectorySyncCallback = worldloom::core::PersistenceDirectorySyncCallback;
    // 跨进程锁注入点。
    using LockAcquireCallback = worldloom::core::PersistenceLockCallback;
    using LockReleaseCallback = worldloom::core::PersistenceLockCallback;

    // 显式释放填写回执，意外异常由基础层作用域自动清理。
    using LockScope = worldloom::core::PersistenceLockScope<WorldPackageReleasePersistReceipt>;

    [[nodiscard]] static WorldPackageReleasePersistReceipt SaveToFile(
        const WorldPackageReleaseDocument& document,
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
        WorldPackageReleaseDocument* output,
        std::string* error_message = nullptr
    );

private:
    [[nodiscard]] static ErrorCode LoadFromFileImpl(
        const std::string& path,
        WorldPackageReleaseDocument* output,
        std::string* error_message,
        bool recover
    );

};

// 字段内容索引与规则实现来源索引。
// 进程内作者元数据，不写入任何持久化格式；宿主显式调用 Build* 生成，
// 生命周期由宿主控制。跨层边界：`WorldPackageRuleSourceEntry` 只存 u32 rule_id 句柄值，
// 不持有 kernel 层 RuleDefinition 指针。
// 类定义放在本头文件末尾而非 world_package_lock.hpp：`BuildFieldContentIndex`
// 与 `FindReleaseEntry` 需要访问 `WorldPackageReleaseEntry` 完整定义，
// 该类型在本文件定义；`world_package_lock.hpp` 只做前向声明以打破循环 include。
class WorldPackageContentIndex {
public:
    // 从已解析锁定集 + 发布描述条目 + 可选字段值快照集合，
    // 构造按 field_id 索引的字段内容索引。
    // 前置：manifests 与 lock_entries 已通过 WorldPackageLockResolver 校验；
    //      release_entries 中每条 (package_id, version, content_fingerprint)
    //      对应 lock_entries 中的一条锁定条目；content_fingerprint 非零。
    // 后置：output->entries.size() <= kWorldPackageMaxFieldContentIndexEntries，
    //      按 field_id 升序；聚合 value_set 只为唯一来源字段附值。
    // 失败：任一步失败 output->entries 保持传入状态。
    [[nodiscard]] static ErrorCode BuildFieldContentIndex(
        std::span<const WorldPackageManifest> manifests,
        std::span<const WorldPackageLockEntry> lock_entries,
        std::span<const WorldPackageReleaseEntry> release_entries,
        const WorldPackageFieldValueSet* value_set,
        WorldPackageFieldContentIndex* output,
        std::string* error_message = nullptr,
        WorldPackageDiagnostic* diagnostic = nullptr
    );

    // 从宿主提交的规则来源绑定集合，构造按 rule_id 索引的规则实现来源索引。
    // 前置：bindings.size() <= kWorldPackageMaxRuleSourceEntries；每条 rule_id、
    //      package_id、content_fingerprint 非零；rule_id 不重复。
    // 后置：output->entries 按 rule_id 升序；每条与输入 bindings 一一对应。
    // 失败：任一步失败 output->entries 保持传入状态。
    [[nodiscard]] static ErrorCode BuildRuleSourceIndex(
        std::span<const WorldPackageRuleSourceBinding> bindings,
        WorldPackageRuleSourceIndex* output,
        std::string* error_message = nullptr,
        WorldPackageDiagnostic* diagnostic = nullptr
    );

    // 便捷查询：从索引中按 field_id 查找首条条目；未命中返回 nullptr。
    [[nodiscard]] static const WorldPackageFieldContentIndexEntry* FindField(
        const WorldPackageFieldContentIndex& index,
        u64 field_id
    );

    // 便捷查询：从索引中按 rule_id 查找条目；未命中返回 nullptr。
    [[nodiscard]] static const WorldPackageRuleSourceEntry* FindRule(
        const WorldPackageRuleSourceIndex& index,
        u32 rule_id
    );

private:
    // 在发布描述集合中查找匹配 (package_id, version) 的条目。
    [[nodiscard]] static const WorldPackageReleaseEntry* FindReleaseEntry(
        std::span<const WorldPackageReleaseEntry> releases,
        u32 package_id,
        const SemVerVersionPOD& version
    );

    [[nodiscard]] static ErrorCode Fail(
        ErrorCode code,
        WorldPackageDiagnosticKind kind,
        u32 package_id,
        u32 related_package_id,
        const char* message,
        const char* remediation,
        std::string* error_message,
        WorldPackageDiagnostic* diagnostic
    );
};

// WLP1 通用包内容解析器。
// 消费 WorldPackageLoadedContent.bytes（20 字节头部 + 20 字节字段条目头 + 载荷），
// 产出 WorldPackageFieldValueSet 供 DS3-PACK-18 BuildFieldContentIndex 直接复用。
// 解析器只读入已加载 blob，不写入持久化格式；失败路径不修改 output。
class WorldPackageContentParser {
public:
    [[nodiscard]] static ErrorCode Parse(
        const WorldPackageLoadedContent& content,
        WorldPackageFieldValueSet* output,
        std::string* error_message = nullptr,
        WorldPackageDiagnostic* diagnostic = nullptr
    );

private:
    // 读取小端整数：T 为载荷类型，U 为目标类型；载荷字节数为 sizeof(T)。
    template <typename T, typename U>
    [[nodiscard]] static U LoadLittleEndian(const u8* bytes) noexcept {
        T value{};
        std::memcpy(&value, bytes, sizeof(T));
        return static_cast<U>(value);
    }

    // 校验单条条目的 kind 与 value_size 组合是否合法。
    [[nodiscard]] static bool ValidateEntryShape(
        const WorldPackageContentFieldEntry& entry
    ) noexcept;

    [[nodiscard]] static ErrorCode Fail(
        ErrorCode code,
        WorldPackageDiagnosticKind kind,
        u32 package_id,
        u32 related_package_id,
        const char* message,
        const char* remediation,
        std::string* error_message,
        WorldPackageDiagnostic* diagnostic
    );
};

} // namespace worldloom::package
