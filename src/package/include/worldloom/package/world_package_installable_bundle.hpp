#pragma once

// DS3 契约 12：可安装发布格式 WLR1。
// WPR1 是"清单"（发布描述），WLR1 是"清单 + 内容字节"的单文件安装容器。
// 布局：24 字节固定头 → WPR1 编码后的发布描述 → 条目清单（24 字节/条）→
// 内容字节（按发布描述的锁定顺序连续排列，无填充）。
//
// 从 WLR1 创建运行时：Decode 后提取 document 与 blobs，
// 再调用 WorldPackageGeneralRuntimeFactory::CreateWithReleaseContent。
//
// 与 LLD-M03 的字节级 VFS（mmap / LZ4 / Zstd 流式管道 / 4096 槽位路径哈希表）
// 是两条独立接口：两者不共享字节布局、不共享错误码、不共享内存模型。

#include <worldloom/core/error_codes.hpp>
#include <worldloom/core/types.hpp>
#include <worldloom/package/world_package_lock.hpp>
#include <worldloom/package/world_package_persistence_utils.hpp>
#include <worldloom/package/world_package_release.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <limits>
#include <memory>
#include <span>
#include <string>
#include <system_error>
#include <type_traits>
#include <vector>

namespace worldloom::package {

using namespace worldloom::core;

inline constexpr u32 kWorldPackageInstallableMagic = 0x31524C57u; // 小端字节为 "WLR1"
inline constexpr u32 kWorldPackageInstallableSchemaVersion = 1;
inline constexpr std::size_t kWorldPackageInstallableHeaderBytes = 24;
inline constexpr u64 kWorldPackageInstallableMaxPayloadBytes =
    4ull * 1024ull * 1024ull; // 4 MiB，比 WPR1 大以容纳内容

// 24 字节固定头：magic(4) + schema_version(4) + entry_count(4) +
// release_fingerprint(8) + release_document_bytes(4)。
// 结构体自然对齐会得到 32 字节（release_fingerprint 后 padding），因此采用
// #pragma pack(push, 1) 锁定字节布局；字节序列本身按小端逐字段写出。
#pragma pack(push, 1)
struct WorldPackageInstallableBundleHeader {
    u32 magic = kWorldPackageInstallableMagic;
    u32 schema_version = kWorldPackageInstallableSchemaVersion;
    u32 entry_count = 0;
    u64 release_fingerprint = 0;
    u32 release_document_bytes = 0;
};
#pragma pack(pop)

static_assert(sizeof(WorldPackageInstallableBundleHeader) == 24);
static_assert(std::is_trivially_copyable_v<WorldPackageInstallableBundleHeader>);
static_assert(kWorldPackageInstallableHeaderBytes == 24);
static_assert(kWorldPackageInstallableMagic == 0x31524C57u);

// 每条清单 24 字节：package_id(4) + major(4) + minor(4) + patch(4) +
// content_offset(4) + content_size(4)。六字段全 u32，自然对齐即 24 字节，
// 无需 pack；偏移与字段顺序由 kWorldPackageInstallableEntryBytes 常量约束。
struct WorldPackageInstallableBundleEntry {
    u32 package_id = 0;
    u32 major = 0;
    u32 minor = 0;
    u32 patch = 0;
    u32 content_offset = 0; // 相对头部结束（字节 24）起算
    u32 content_size = 0;

    [[nodiscard]] constexpr SemVerVersionPOD Version() const noexcept {
        return SemVerVersionPOD{major, minor, patch};
    }
};

static_assert(sizeof(WorldPackageInstallableBundleEntry) == 24);
static_assert(std::is_trivially_copyable_v<WorldPackageInstallableBundleEntry>);

// 清单每条 24 字节（非 20），因为保留 4 字节对齐槽（未声明字段，仅
// 结构字段自然对齐），字节布局仍是紧凑 24 字节；常量见 kBundleEntryBytes。
inline constexpr std::size_t kWorldPackageInstallableEntryBytes =
    sizeof(WorldPackageInstallableBundleEntry);

// Bundle 结构承载三段字节：WPR1 编码后的发布描述、按锁定顺序排列的条目清单、
// 内容字节流。content_bytes 中每条 blob 的偏移由 entries[i].content_offset
// 与 entries[i].content_size 唯一定位。
struct WorldPackageInstallableBundle {
    WorldPackageInstallableBundleHeader header{};
    std::vector<u8> release_document_bytes = std::vector<u8>(0);
    std::vector<WorldPackageInstallableBundleEntry> entries = std::vector<WorldPackageInstallableBundleEntry>(0);
    std::vector<u8> content_bytes = std::vector<u8>(0);
};

class WorldPackageInstallableBundleCodec {
public:
    [[nodiscard]] static ErrorCode Build(
        const WorldPackageReleaseDocument& document,
        std::span<const WorldPackageContentBlob> content_inputs,
        WorldPackageInstallableBundle* output,
        std::string* error_message = nullptr
    ) {
        if (output == nullptr) {
            return Fail(
                ErrorCode::ERR_WORLD_PACKAGE_INSTALLABLE_INVALID,
                "installable bundle output is null",
                error_message
            );
        }
        if (document.entries.empty() || content_inputs.empty() ||
            document.entries.size() != content_inputs.size()) {
            return Fail(
                ErrorCode::ERR_WORLD_PACKAGE_INSTALLABLE_INVALID,
                "installable bundle entry and content counts must match and be non-empty",
                error_message
            );
        }
        if (document.entries.size() > kWorldPackageMaxManifests) {
            return Fail(
                ErrorCode::ERR_WORLD_PACKAGE_INSTALLABLE_INVALID,
                "installable bundle exceeds maximum manifest count",
                error_message
            );
        }
        const u64 expected_fingerprint = ComputeWorldPackageReleaseFingerprint(
            document.lock_fingerprint,
            std::span<const WorldPackageReleaseEntry>(
                document.entries.data(),
                document.entries.size()
            )
        );
        if (document.release_fingerprint == 0 ||
            document.release_fingerprint != expected_fingerprint) {
            return Fail(
                ErrorCode::ERR_WORLD_PACKAGE_INSTALLABLE_INVALID,
                "installable bundle release fingerprint mismatch",
                error_message
            );
        }

        std::vector<u8> release_document_bytes = std::vector<u8>(0);
        const ErrorCode release_encode = WorldPackageReleaseCodec::Encode(
            document,
            &release_document_bytes,
            error_message
        );
        if (release_encode != ErrorCode::SUCCESS) return release_encode;

        try {
            WorldPackageInstallableBundle bundle;
            bundle.header.magic = kWorldPackageInstallableMagic;
            bundle.header.schema_version = kWorldPackageInstallableSchemaVersion;
            bundle.header.entry_count = static_cast<u32>(document.entries.size());
            bundle.header.release_fingerprint = document.release_fingerprint;
            bundle.header.release_document_bytes =
                static_cast<u32>(release_document_bytes.size());
            bundle.release_document_bytes = std::move(release_document_bytes);
            bundle.entries.reserve(document.entries.size());

            const u64 metadata_bytes = static_cast<u64>(kWorldPackageInstallableHeaderBytes) +
                bundle.release_document_bytes.size() +
                static_cast<u64>(document.entries.size()) * kWorldPackageInstallableEntryBytes;
            if (metadata_bytes > kWorldPackageInstallableMaxPayloadBytes)
                return Fail(ErrorCode::ERR_WORLD_PACKAGE_INSTALLABLE_INVALID,
                            "installable metadata exceeds aggregate capacity", error_message);
            u64 running_offset = 0;
            for (const WorldPackageReleaseEntry& release_entry : document.entries) {
                const auto found = std::find_if(
                    content_inputs.begin(),
                    content_inputs.end(),
                    [&release_entry](const WorldPackageContentBlob& candidate) {
                        return candidate.package_id == release_entry.lock_entry.package_id &&
                               candidate.version == release_entry.lock_entry.version;
                    }
                );
                if (found == content_inputs.end()) {
                    return Fail(
                        ErrorCode::ERR_WORLD_PACKAGE_INSTALLABLE_INVALID,
                        "installable bundle content blob missing for entry",
                        error_message
                    );
                }
                if (found->bytes.size() != release_entry.content_size ||
                    release_entry.content_size > static_cast<u64>(kWorldPackageInstallableMaxPayloadBytes)) {
                    return Fail(
                        ErrorCode::ERR_WORLD_PACKAGE_INSTALLABLE_INVALID,
                        "installable bundle content size mismatch",
                        error_message
                    );
                }
                const u64 fingerprint = ComputeWorldPackageContentFingerprint(found->bytes);
                if (fingerprint != release_entry.content_fingerprint) {
                    return Fail(
                        ErrorCode::ERR_WORLD_PACKAGE_INSTALLABLE_INVALID,
                        "installable bundle content fingerprint mismatch",
                        error_message
                    );
                }
                if (found->bytes.size() > kWorldPackageInstallableMaxPayloadBytes - metadata_bytes - running_offset)
                    return Fail(ErrorCode::ERR_WORLD_PACKAGE_INSTALLABLE_INVALID,
                                "installable content exceeds aggregate capacity", error_message);
                WorldPackageInstallableBundleEntry bundle_entry;
                bundle_entry.package_id = release_entry.lock_entry.package_id;
                bundle_entry.major = release_entry.lock_entry.version.major;
                bundle_entry.minor = release_entry.lock_entry.version.minor;
                bundle_entry.patch = release_entry.lock_entry.version.patch;
                bundle_entry.content_offset = static_cast<u32>(running_offset);
                bundle_entry.content_size = static_cast<u32>(found->bytes.size());
                bundle.entries.push_back(bundle_entry);
                bundle.content_bytes.insert(
                    bundle.content_bytes.end(),
                    found->bytes.begin(),
                    found->bytes.end()
                );
                running_offset += found->bytes.size();
            }
            *output = std::move(bundle);
            return ErrorCode::SUCCESS;
        } catch (...) {
            return Fail(
                ErrorCode::ERR_WORLD_PACKAGE_INSTALLABLE_INVALID,
                "installable bundle build allocation failed",
                error_message
            );
        }
    }

    [[nodiscard]] static ErrorCode Encode(
        const WorldPackageInstallableBundle& bundle,
        std::vector<u8>* output,
        std::string* error_message = nullptr
    ) {
        if (output == nullptr) {
            return Fail(
                ErrorCode::ERR_WORLD_PACKAGE_INSTALLABLE_INVALID,
                "installable bundle output is null",
                error_message
            );
        }
        if (bundle.header.magic != kWorldPackageInstallableMagic ||
            bundle.header.schema_version != kWorldPackageInstallableSchemaVersion ||
            bundle.header.entry_count != bundle.entries.size() ||
            bundle.header.entry_count > kWorldPackageMaxManifests ||
            bundle.header.release_document_bytes != bundle.release_document_bytes.size() ||
            bundle.header.release_document_bytes < kWorldPackageReleaseHeaderBytes) {
            return Fail(
                ErrorCode::ERR_WORLD_PACKAGE_INSTALLABLE_INVALID,
                "installable bundle header fields inconsistent",
                error_message
            );
        }
        const u64 release_size = bundle.release_document_bytes.size();
        const u64 entry_bytes =
            static_cast<u64>(bundle.entries.size()) * kWorldPackageInstallableEntryBytes;
        const u64 total = kWorldPackageInstallableHeaderBytes + release_size + entry_bytes +
                          bundle.content_bytes.size();
        if (total > kWorldPackageInstallableMaxPayloadBytes) {
            return Fail(
                ErrorCode::ERR_WORLD_PACKAGE_INSTALLABLE_INVALID,
                "installable bundle payload exceeds maximum size",
                error_message
            );
        }
        try {
            std::vector<u8> bytes = std::vector<u8>(0);
            bytes.reserve(static_cast<std::size_t>(total));
            for (const u8 value : {
                     static_cast<u8>(bundle.header.magic & 0xFFu),
                     static_cast<u8>((bundle.header.magic >> 8) & 0xFFu),
                     static_cast<u8>((bundle.header.magic >> 16) & 0xFFu),
                     static_cast<u8>((bundle.header.magic >> 24) & 0xFFu),
                     static_cast<u8>(bundle.header.schema_version & 0xFFu),
                     static_cast<u8>((bundle.header.schema_version >> 8) & 0xFFu),
                     static_cast<u8>((bundle.header.schema_version >> 16) & 0xFFu),
                     static_cast<u8>((bundle.header.schema_version >> 24) & 0xFFu),
                     static_cast<u8>(bundle.header.entry_count & 0xFFu),
                     static_cast<u8>((bundle.header.entry_count >> 8) & 0xFFu),
                     static_cast<u8>((bundle.header.entry_count >> 16) & 0xFFu),
                     static_cast<u8>((bundle.header.entry_count >> 24) & 0xFFu),
                     static_cast<u8>(bundle.header.release_fingerprint & 0xFFull),
                     static_cast<u8>((bundle.header.release_fingerprint >> 8) & 0xFFull),
                     static_cast<u8>((bundle.header.release_fingerprint >> 16) & 0xFFull),
                     static_cast<u8>((bundle.header.release_fingerprint >> 24) & 0xFFull),
                     static_cast<u8>((bundle.header.release_fingerprint >> 32) & 0xFFull),
                     static_cast<u8>((bundle.header.release_fingerprint >> 40) & 0xFFull),
                     static_cast<u8>((bundle.header.release_fingerprint >> 48) & 0xFFull),
                     static_cast<u8>((bundle.header.release_fingerprint >> 56) & 0xFFull),
                     static_cast<u8>(bundle.header.release_document_bytes & 0xFFu),
                     static_cast<u8>((bundle.header.release_document_bytes >> 8) & 0xFFu),
                     static_cast<u8>((bundle.header.release_document_bytes >> 16) & 0xFFu),
                     static_cast<u8>((bundle.header.release_document_bytes >> 24) & 0xFFu)
                 }) {
                bytes.push_back(value);
            }
            bytes.insert(
                bytes.end(),
                bundle.release_document_bytes.begin(),
                bundle.release_document_bytes.end()
            );
            for (const WorldPackageInstallableBundleEntry& entry : bundle.entries) {
                for (const u32 value :
                     {entry.package_id, entry.major, entry.minor, entry.patch,
                      entry.content_offset, entry.content_size}) {
                    bytes.push_back(static_cast<u8>(value & 0xFFu));
                    bytes.push_back(static_cast<u8>((value >> 8) & 0xFFu));
                    bytes.push_back(static_cast<u8>((value >> 16) & 0xFFu));
                    bytes.push_back(static_cast<u8>((value >> 24) & 0xFFu));
                }
            }
            bytes.insert(
                bytes.end(),
                bundle.content_bytes.begin(),
                bundle.content_bytes.end()
            );
            *output = std::move(bytes);
            return ErrorCode::SUCCESS;
        } catch (...) {
            return Fail(
                ErrorCode::ERR_WORLD_PACKAGE_INSTALLABLE_INVALID,
                "installable bundle encode allocation failed",
                error_message
            );
        }
    }

    [[nodiscard]] static ErrorCode Decode(
        std::span<const u8> input,
        WorldPackageInstallableBundle* output,
        std::string* error_message = nullptr
    ) {
        if (output == nullptr) {
            return Fail(
                ErrorCode::ERR_WORLD_PACKAGE_INSTALLABLE_INVALID,
                "installable bundle output is null",
                error_message
            );
        }
        try {
            if (input.size() < kWorldPackageInstallableHeaderBytes) {
                return Fail(
                    ErrorCode::ERR_WORLD_PACKAGE_INSTALLABLE_INVALID,
                    "installable bundle header truncated",
                    error_message
                );
            }
            ByteReader header(input.first(kWorldPackageInstallableHeaderBytes));
            u32 magic = 0;
            u32 schema_version = 0;
            u32 entry_count = 0;
            u64 release_fingerprint = 0;
            u32 release_document_bytes = 0;
            if (!header.ReadU32(&magic) || !header.ReadU32(&schema_version) ||
                !header.ReadU32(&entry_count) || !header.ReadU64(&release_fingerprint) ||
                !header.ReadU32(&release_document_bytes)) {
                return Fail(
                    ErrorCode::ERR_WORLD_PACKAGE_INSTALLABLE_INVALID,
                    "installable bundle header fields unreadable",
                    error_message
                );
            }
            if (magic != kWorldPackageInstallableMagic) {
                return Fail(
                    ErrorCode::ERR_WORLD_PACKAGE_INSTALLABLE_INVALID,
                    "installable bundle magic mismatch",
                    error_message
                );
            }
            if (schema_version != kWorldPackageInstallableSchemaVersion) {
                return Fail(
                    ErrorCode::ERR_WORLD_PACKAGE_INSTALLABLE_VERSION,
                    "installable bundle schema version unsupported",
                    error_message
                );
            }
            if (release_document_bytes < kWorldPackageReleaseHeaderBytes ||
                entry_count > kWorldPackageMaxManifests) {
                return Fail(
                    ErrorCode::ERR_WORLD_PACKAGE_INSTALLABLE_INVALID,
                    "installable bundle header bounds invalid",
                    error_message
                );
            }
            const u64 expected_total = kWorldPackageInstallableHeaderBytes +
                                       release_document_bytes +
                                       static_cast<u64>(entry_count) *
                                           kWorldPackageInstallableEntryBytes;
            if (input.size() > kWorldPackageInstallableMaxPayloadBytes || expected_total > input.size() ||
                expected_total > kWorldPackageInstallableMaxPayloadBytes) {
                return Fail(
                    ErrorCode::ERR_WORLD_PACKAGE_INSTALLABLE_INVALID,
                    "installable bundle payload length invalid",
                    error_message
                );
            }
            const auto release_span = input.subspan(
                kWorldPackageInstallableHeaderBytes,
                static_cast<std::size_t>(release_document_bytes)
            );
            WorldPackageReleaseDocument release_document;
            const ErrorCode release_decode = WorldPackageReleaseCodec::Decode(
                release_span,
                &release_document,
                error_message
            );
            if (release_decode != ErrorCode::SUCCESS) return release_decode;
            if (release_document.release_fingerprint != release_fingerprint) {
                return Fail(
                    ErrorCode::ERR_WORLD_PACKAGE_INSTALLABLE_INVALID,
                    "installable bundle release fingerprint mismatch",
                    error_message
                );
            }
            if (release_document.entries.size() != entry_count) {
                return Fail(
                    ErrorCode::ERR_WORLD_PACKAGE_INSTALLABLE_INVALID,
                    "installable bundle entry count mismatch with release document",
                    error_message
                );
            }

            const std::size_t entry_table_offset =
                kWorldPackageInstallableHeaderBytes + release_document_bytes;
            ByteReader table(input.subspan(
                entry_table_offset,
                static_cast<std::size_t>(entry_count) * kWorldPackageInstallableEntryBytes
            ));
            std::vector<WorldPackageInstallableBundleEntry> entries = std::vector<WorldPackageInstallableBundleEntry>(0);
            entries.reserve(entry_count);
            u64 running_content = 0;
            for (u32 i = 0; i < entry_count; ++i) {
                WorldPackageInstallableBundleEntry entry;
                if (!table.ReadU32(&entry.package_id) ||
                    !table.ReadU32(&entry.major) || !table.ReadU32(&entry.minor) ||
                    !table.ReadU32(&entry.patch) || !table.ReadU32(&entry.content_offset) ||
                    !table.ReadU32(&entry.content_size)) {
                    return Fail(
                        ErrorCode::ERR_WORLD_PACKAGE_INSTALLABLE_INVALID,
                        "installable bundle entry fields unreadable",
                        error_message
                    );
                }
                const WorldPackageReleaseEntry& release_entry = release_document.entries[i];
                if (entry.package_id != release_entry.lock_entry.package_id ||
                    entry.major != release_entry.lock_entry.version.major ||
                    entry.minor != release_entry.lock_entry.version.minor ||
                    entry.patch != release_entry.lock_entry.version.patch ||
                    static_cast<u64>(entry.content_size) != release_entry.content_size ||
                    release_entry.content_size > kWorldPackageInstallableMaxPayloadBytes) {
                    return Fail(
                        ErrorCode::ERR_WORLD_PACKAGE_INSTALLABLE_INVALID,
                        "installable bundle entry metadata mismatch with release document",
                        error_message
                    );
                }
                if (entry.content_offset != running_content) {
                    return Fail(
                        ErrorCode::ERR_WORLD_PACKAGE_INSTALLABLE_INVALID,
                        "installable bundle content offsets not contiguous",
                        error_message
                    );
                }
                entries.push_back(entry);
                running_content += entry.content_size;
            }
            if (running_content > input.size() -
                (entry_table_offset +
                 static_cast<std::size_t>(entry_count) * kWorldPackageInstallableEntryBytes)) {
                return Fail(
                    ErrorCode::ERR_WORLD_PACKAGE_INSTALLABLE_INVALID,
                    "installable bundle content bytes missing",
                    error_message
                );
            }
            const std::size_t content_offset =
                entry_table_offset +
                static_cast<std::size_t>(entry_count) * kWorldPackageInstallableEntryBytes;
            const u64 expected_exact_total =
                content_offset + running_content;
            if (expected_exact_total != input.size()) {
                return Fail(
                    ErrorCode::ERR_WORLD_PACKAGE_INSTALLABLE_INVALID,
                    "installable bundle trailing bytes",
                    error_message
                );
            }
            for (std::size_t i = 0; i < entries.size(); ++i) {
                const auto span = input.subspan(
                    content_offset + entries[i].content_offset,
                    entries[i].content_size
                );
                const u64 actual_fingerprint = ComputeWorldPackageContentFingerprint(span);
                if (actual_fingerprint != release_document.entries[i].content_fingerprint) {
                    return Fail(
                        ErrorCode::ERR_WORLD_PACKAGE_INSTALLABLE_INVALID,
                        "installable bundle content fingerprint mismatch",
                        error_message
                    );
                }
            }

            WorldPackageInstallableBundle bundle;
            bundle.header.magic = magic;
            bundle.header.schema_version = schema_version;
            bundle.header.entry_count = entry_count;
            bundle.header.release_fingerprint = release_fingerprint;
            bundle.header.release_document_bytes = release_document_bytes;
            bundle.release_document_bytes.assign(release_span.begin(), release_span.end());
            bundle.entries = std::move(entries);
            bundle.content_bytes.assign(
                input.begin() + static_cast<std::ptrdiff_t>(content_offset),
                input.begin() + static_cast<std::ptrdiff_t>(content_offset + running_content)
            );
            *output = std::move(bundle);
            return ErrorCode::SUCCESS;
        } catch (...) {
            return Fail(
                ErrorCode::ERR_WORLD_PACKAGE_INSTALLABLE_INVALID,
                "installable bundle decode allocation failed",
                error_message
            );
        }
    }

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
    ) {
        if (error_message != nullptr) *error_message = reason;
        return code;
    }
};

struct WorldPackageInstallablePersistReceipt {
    ErrorCode error_code = ErrorCode::SUCCESS;
    u64 bytes = 0;
    bool encoded = false;
    bool written = false;
    bool replaced = false;
    bool synced_file = false;   // fsync(tmp) 成功
    bool synced_dir = false;    // 目录 fsync 成功（仅在 replaced == true 后执行）
    // 跨进程文件锁状态。
    bool lock_acquired = false;   // 保存前 AcquireExclusiveLock 成功
    bool lock_released = false;   // 保存后 ReleaseExclusiveLock 成功（含异常路径）
    bool recovered      = false;  // 保存回执中保持 false。

    [[nodiscard]] bool Succeeded() const noexcept {
        return error_code == ErrorCode::SUCCESS && encoded && written && replaced;
    }
};

// 文件持久化复用基础层临时文件替换流程；替换前失败清理 .tmp，
// 替换后的目录同步失败保留目标，并通过回执报告采用和同步阶段。
class WorldPackageInstallableBundleStore {
public:
    // 与 WorldPersistenceStore 一致的三个可选注入点。
    using ReplaceCallback = worldloom::core::FileReplaceCallback;
    using FlushCallback = worldloom::core::PersistenceFlushCallback;
    using DirectorySyncCallback = worldloom::core::PersistenceDirectorySyncCallback;
    // 跨进程锁注入点。
    using LockAcquireCallback = worldloom::core::PersistenceLockCallback;
    using LockReleaseCallback = worldloom::core::PersistenceLockCallback;

    // 显式释放填写回执，意外异常由基础层作用域自动清理。
    using LockScope = worldloom::core::PersistenceLockScope<WorldPackageInstallablePersistReceipt>;

    [[nodiscard]] static WorldPackageInstallablePersistReceipt SaveToFile(
        const WorldPackageInstallableBundle& bundle,
        const std::string& path,
        std::vector<u8>* encoded_output = nullptr,
        const ReplaceCallback& replace_callback = {},
        const FlushCallback& flush_callback = {},
        const DirectorySyncCallback& dir_sync_callback = {},
        const LockAcquireCallback& lock_acquire_callback = {},
        const LockReleaseCallback& lock_release_callback = {}
    ) {
        WorldPackageInstallablePersistReceipt receipt;
        if (path.empty()) {
            receipt.error_code = ErrorCode::ERR_WORLD_PACKAGE_INSTALLABLE_WRITE_FAILED;
            return receipt;
        }

        LockScope scope;
        scope.acquire = &lock_acquire_callback;
        scope.release = &lock_release_callback;
        scope.lock_path = path + ".lock";
        if (!scope.Acquire(&receipt)) return receipt;

        std::vector<u8> encoded = std::vector<u8>(0);
        std::string encode_error = std::string(0, '\0');
        const ErrorCode encode_code = WorldPackageInstallableBundleCodec::Encode(
            bundle, &encoded, &encode_error);
        receipt.bytes = encoded.size();
        receipt.error_code = encode_code;
        receipt.encoded = encode_code == ErrorCode::SUCCESS;
        if (receipt.encoded && encoded_output != nullptr) *encoded_output = encoded;
        if (encode_code == ErrorCode::SUCCESS) {
            worldloom::core::PersistEncodedFile(encoded, path,
                ErrorCode::ERR_WORLD_PACKAGE_INSTALLABLE_WRITE_FAILED, &receipt,
                replace_callback, flush_callback, dir_sync_callback);
        }
        scope.Release(&receipt);
        return receipt;
    }

    [[nodiscard]] static ErrorCode LoadFromFile(
        const std::string& path,
        WorldPackageInstallableBundle* output,
        std::string* error_message = nullptr
    ) {
        return LoadFromFileImpl(path, output, error_message, true);
    }

private:
    [[nodiscard]] static ErrorCode LoadFromFileImpl(
        const std::string& path,
        WorldPackageInstallableBundle* output,
        std::string* error_message,
        bool recover
    ) {
        if (output == nullptr) {
            if (error_message != nullptr) *error_message = "installable bundle output is null";
            return ErrorCode::ERR_WORLD_PACKAGE_INSTALLABLE_INVALID;
        }
        if (path.empty()) {
            if (error_message != nullptr) *error_message = "installable bundle path is empty";
            return ErrorCode::ERR_WORLD_PACKAGE_INSTALLABLE_READ_FAILED;
        }
        std::error_code lock_probe_error;
        const bool recover_tmp = recover && std::filesystem::exists(
            worldloom::core::PlatformPath(path + ".tmp"), lock_probe_error) && !lock_probe_error;
        ScopedExclusiveLock file_lock(recover_tmp ? path + ".lock" : "");
        if (recover_tmp && !file_lock.Acquired()) {
            if (error_message != nullptr) *error_message = "installable bundle is busy";
            return ErrorCode::ERR_WORLD_PACKAGE_INSTALL_LOCK_ACQUIRE_FAILED;
        }

        // 断电恢复：目标文件缺失或损坏时，尝试把残留 .tmp 提升为目标。
        // 提升只在 tmp 字节可被 Codec 解码成功时发生；tmp 也是半成品时直接删除。
        const std::string tmp_path = path + ".tmp";
        std::error_code exists_ec;
        if (recover_tmp && std::filesystem::exists(worldloom::core::PlatformPath(tmp_path), exists_ec) && !exists_ec) {
            WorldPackageInstallableBundle candidate;
            std::string decode_error = std::string(0, '\0');
            const ErrorCode decode_code = LoadFromFileImpl(
                tmp_path,
                &candidate,
                &decode_error,
                false
            );
            if (decode_code == ErrorCode::SUCCESS) {
                // tmp 完整：提升为目标。
                const bool promoted = worldloom::core::AtomicReplaceFile(tmp_path, path);
                if (!promoted) {
                    if (error_message != nullptr) *error_message = "installable bundle recovery failed to promote temporary file";
                    return ErrorCode::ERR_WORLD_PACKAGE_INSTALL_RECOVERY_FAILED;
                }
                std::error_code remove_ec;
                std::filesystem::remove(worldloom::core::PlatformPath(tmp_path), remove_ec);
                // 通过正常路径继续读取（避免二次进入恢复分支）。
            } else {
                // tmp 是半成品：清理后继续读目标（宿主可能仍能读到旧版有效文件）。
                std::error_code remove_ec;
                std::filesystem::remove(worldloom::core::PlatformPath(tmp_path), remove_ec);
            }
        }

        std::ifstream stream(path, std::ios::binary);
        if (!stream.is_open()) {
            if (error_message != nullptr) *error_message = "installable bundle cannot be opened";
            return ErrorCode::ERR_WORLD_PACKAGE_INSTALLABLE_READ_FAILED;
        }
        try {
            std::vector<u8> bytes{
                std::istreambuf_iterator<char>(stream),
                std::istreambuf_iterator<char>()
            };
            if (!stream.eof() && stream.fail()) {
                if (error_message != nullptr) *error_message = "installable bundle read stream failed";
                return ErrorCode::ERR_WORLD_PACKAGE_INSTALLABLE_READ_FAILED;
            }
            return WorldPackageInstallableBundleCodec::Decode(bytes, output, error_message);
        } catch (...) {
            if (error_message != nullptr) *error_message = "installable bundle read allocation failed";
            return ErrorCode::ERR_WORLD_PACKAGE_INSTALLABLE_READ_FAILED;
        }
    }

};

} // namespace worldloom::package
