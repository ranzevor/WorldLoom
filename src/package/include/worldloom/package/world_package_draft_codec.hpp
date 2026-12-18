#pragma once

#include <worldloom/package/world_package_draft.hpp>
#include <worldloom/package/world_package_persistence_utils.hpp>

#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <limits>
#include <span>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

namespace worldloom::package {

inline constexpr u32 kWorldPackageDraftMagic = 0x31444C57u; // 小端字节为 "WLD1"
inline constexpr std::size_t kWorldPackageDraftHeaderBytes = 24;
inline constexpr u64 kWorldPackageDraftMaxPayloadBytes = 1ull * 1024ull * 1024ull;

// 草稿格式只保存可编辑清单；锁定集和预览检查点需要在读取后重新生成。
class WorldPackageDraftCodec {
public:
    [[nodiscard]] static ErrorCode Encode(
        const WorldPackageDraftDocument& document,
        std::vector<u8>* output,
        std::string* error_message = nullptr
    ) {
        if (output == nullptr) {
            return Fail(
                ErrorCode::ERR_WORLD_PACKAGE_DRAFT_INVALID,
                "作者草稿文档编码输出不能为空",
                error_message
            );
        }
        if (document.schema_version != kWorldPackageDraftSchemaVersion) {
            return Fail(
                ErrorCode::ERR_WORLD_PACKAGE_DRAFT_VERSION,
                "作者草稿文档版本不受当前编码器支持",
                error_message
            );
        }
        const ErrorCode valid = Validate(document, error_message);
        if (valid != ErrorCode::SUCCESS) return valid;

        try {
            ByteWriter payload;
            if (!payload.PutU64(document.draft_id) ||
                !payload.PutU64(document.revision) ||
                !payload.PutU64(static_cast<u64>(document.manifests.size()))) {
                return Fail(
                    ErrorCode::ERR_WORLD_PACKAGE_DRAFT_INVALID,
                    "作者草稿文档载荷无法编码",
                    error_message
                );
            }
            for (const WorldPackageManifest& manifest : document.manifests) {
                if (!WriteManifest(manifest, &payload)) {
                    return Fail(
                        ErrorCode::ERR_WORLD_PACKAGE_DRAFT_INVALID,
                        "作者草稿清单无法编码",
                        error_message
                    );
                }
            }
            if (payload.bytes.size() > kWorldPackageDraftMaxPayloadBytes) {
                return Fail(
                    ErrorCode::ERR_WORLD_PACKAGE_DRAFT_INVALID,
                    "作者草稿文档载荷超过允许大小",
                    error_message
                );
            }

            ByteWriter encoded;
            if (!encoded.PutU32(kWorldPackageDraftMagic) ||
                !encoded.PutU32(document.schema_version) ||
                !encoded.PutU64(static_cast<u64>(payload.bytes.size())) ||
                !encoded.PutU64(Checksum(payload.bytes)) ||
                !encoded.PutBytes(payload.bytes)) {
                return Fail(
                    ErrorCode::ERR_WORLD_PACKAGE_DRAFT_INVALID,
                    "作者草稿文档头部无法编码",
                    error_message
                );
            }
            *output = std::move(encoded.bytes);
            return ErrorCode::SUCCESS;
        } catch (...) {
            return Fail(
                ErrorCode::ERR_WORLD_PACKAGE_DRAFT_INVALID,
                "作者草稿文档编码分配失败",
                error_message
            );
        }
    }

    [[nodiscard]] static ErrorCode Decode(
        std::span<const u8> input,
        WorldPackageDraftDocument* output,
        std::string* error_message = nullptr
    ) {
        if (output == nullptr) {
            return Fail(
                ErrorCode::ERR_WORLD_PACKAGE_DRAFT_INVALID,
                "作者草稿文档解码输出不能为空",
                error_message
            );
        }
        try {
            if (input.size() < kWorldPackageDraftHeaderBytes) {
                return Fail(
                    ErrorCode::ERR_WORLD_PACKAGE_DRAFT_INVALID,
                    "作者草稿文档头部不完整",
                    error_message
                );
            }
            ByteReader header(input.first(kWorldPackageDraftHeaderBytes));
            u32 magic = 0;
            u32 version = 0;
            u64 payload_bytes = 0;
            u64 checksum = 0;
            if (!header.ReadU32(&magic) || !header.ReadU32(&version) ||
                !header.ReadU64(&payload_bytes) || !header.ReadU64(&checksum) ||
                !header.Done()) {
                return Fail(
                    ErrorCode::ERR_WORLD_PACKAGE_DRAFT_INVALID,
                    "作者草稿文档头部字段无法读取",
                    error_message
                );
            }
            if (magic != kWorldPackageDraftMagic) {
                return Fail(
                    ErrorCode::ERR_WORLD_PACKAGE_DRAFT_INVALID,
                    "作者草稿文档魔数不匹配",
                    error_message
                );
            }
            if (version != kWorldPackageDraftSchemaVersion) {
                return Fail(
                    ErrorCode::ERR_WORLD_PACKAGE_DRAFT_VERSION,
                    "作者草稿文档版本尚未支持",
                    error_message
                );
            }
            if (payload_bytes > kWorldPackageDraftMaxPayloadBytes ||
                payload_bytes != static_cast<u64>(input.size() - kWorldPackageDraftHeaderBytes)) {
                return Fail(
                    ErrorCode::ERR_WORLD_PACKAGE_DRAFT_INVALID,
                    "作者草稿文档载荷长度与头部不一致",
                    error_message
                );
            }
            const auto payload = input.subspan(kWorldPackageDraftHeaderBytes);
            if (Checksum(payload) != checksum) {
                return Fail(
                    ErrorCode::ERR_WORLD_PACKAGE_DRAFT_INVALID,
                    "作者草稿文档校验值不匹配",
                    error_message
                );
            }

            WorldPackageDraftDocument decoded;
            decoded.schema_version = version;
            ByteReader reader(payload);
            std::size_t manifest_count = 0;
            if (!reader.ReadU64(&decoded.draft_id) ||
                !reader.ReadU64(&decoded.revision) ||
                !reader.ReadCount(&manifest_count)) {
                return Fail(
                    ErrorCode::ERR_WORLD_PACKAGE_DRAFT_INVALID,
                    "作者草稿文档载荷字段缺失",
                    error_message
                );
            }
            decoded.manifests.reserve(manifest_count);
            for (std::size_t index = 0; index < manifest_count; ++index) {
                WorldPackageManifest manifest;
                if (!ReadManifest(&reader, &manifest)) {
                    return Fail(
                        ErrorCode::ERR_WORLD_PACKAGE_DRAFT_INVALID,
                        "作者草稿清单字段缺失或无效",
                        error_message
                    );
                }
                decoded.manifests.push_back(std::move(manifest));
            }
            if (!reader.Done()) {
                return Fail(
                    ErrorCode::ERR_WORLD_PACKAGE_DRAFT_INVALID,
                    "作者草稿文档包含未声明的尾部数据",
                    error_message
                );
            }
            const ErrorCode valid = Validate(decoded, error_message);
            if (valid != ErrorCode::SUCCESS) return valid;
            *output = std::move(decoded);
            return ErrorCode::SUCCESS;
        } catch (...) {
            return Fail(
                ErrorCode::ERR_WORLD_PACKAGE_DRAFT_INVALID,
                "作者草稿文档解码分配失败",
                error_message
            );
        }
    }

private:
    class ByteWriter {
    public:
        std::vector<u8> bytes;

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
            // SemVerVersionPOD 按 1 字节打包，不能把成员地址作为对齐的 u32* 使用。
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
    ) {
        if (error_message != nullptr) *error_message = message;
        return code;
    }

    [[nodiscard]] static u64 Checksum(std::span<const u8> bytes) noexcept {
        u64 result = 14695981039346656037ull;
        for (const u8 byte : bytes) {
            result ^= static_cast<u64>(byte);
            result *= 1099511628211ull;
        }
        return result;
    }

    [[nodiscard]] static bool WriteManifest(
        const WorldPackageManifest& manifest,
        ByteWriter* writer
    ) {
        if (writer == nullptr || !writer->PutU32(manifest.package_id) ||
            !writer->PutU32(manifest.version.major) ||
            !writer->PutU32(manifest.version.minor) ||
            !writer->PutU32(manifest.version.patch) ||
            !writer->PutU8(static_cast<u8>(manifest.role)) ||
            !writer->PutU64(manifest.definition_version) ||
            !writer->PutU64(manifest.time_domain_version) ||
            !writer->PutU8(manifest.dependency_count)) {
            return false;
        }
        for (std::size_t index = 0; index < manifest.dependency_count; ++index) {
            const WorldPackageDependency& dependency = manifest.dependencies[index];
            if (!writer->PutU32(dependency.package_id) ||
                !writer->PutU8(static_cast<u8>(dependency.constraint)) ||
                !writer->PutU32(dependency.version.major) ||
                !writer->PutU32(dependency.version.minor) ||
                !writer->PutU32(dependency.version.patch)) {
                return false;
            }
        }
        if (!writer->PutU8(manifest.source_count)) return false;
        for (std::size_t index = 0; index < manifest.source_count; ++index) {
            const WorldPackageSourceDescriptor& source = manifest.source_descriptors[index];
            if (!writer->PutU32(source.source_id) ||
                !writer->PutU32(source.provider_package_id) ||
                !writer->PutU8(static_cast<u8>(source.kind)) ||
                !writer->PutU64(source.source_version) ||
                !writer->PutU64(source.declaration_fingerprint)) {
                return false;
            }
        }
        if (!writer->PutU8(manifest.field_source_count)) return false;
        for (std::size_t index = 0; index < manifest.field_source_count; ++index) {
            const WorldPackageFieldSourceBinding& binding = manifest.field_sources[index];
            if (!writer->PutU64(binding.field_id) ||
                !writer->PutU32(binding.source_id) ||
                !writer->PutU64(binding.field_declaration_fingerprint)) {
                return false;
            }
        }
        return true;
    }

    [[nodiscard]] static bool ReadManifest(
        ByteReader* reader,
        WorldPackageManifest* manifest
    ) {
        if (reader == nullptr || manifest == nullptr) return false;
        u8 role = 0;
        if (!reader->ReadU32(&manifest->package_id) ||
            !reader->ReadVersion(&manifest->version) ||
            !reader->ReadU8(&role) ||
            !reader->ReadU64(&manifest->definition_version) ||
            !reader->ReadU64(&manifest->time_domain_version) ||
            !reader->ReadU8(&manifest->dependency_count) ||
            manifest->dependency_count > kWorldPackageMaxDependencies) {
            return false;
        }
        manifest->role = static_cast<WorldPackageRole>(role);
        for (std::size_t index = 0; index < manifest->dependency_count; ++index) {
            WorldPackageDependency& dependency = manifest->dependencies[index];
            u8 constraint = 0;
            if (!reader->ReadU32(&dependency.package_id) ||
                !reader->ReadU8(&constraint) ||
                !reader->ReadVersion(&dependency.version)) {
                return false;
            }
            dependency.constraint = static_cast<ConstraintOp>(constraint);
        }
        if (!reader->ReadU8(&manifest->source_count) ||
            manifest->source_count > kWorldPackageMaxSourceDescriptors) {
            return false;
        }
        for (std::size_t index = 0; index < manifest->source_count; ++index) {
            WorldPackageSourceDescriptor& source = manifest->source_descriptors[index];
            u8 kind = 0;
            if (!reader->ReadU32(&source.source_id) ||
                !reader->ReadU32(&source.provider_package_id) ||
                !reader->ReadU8(&kind) ||
                !reader->ReadU64(&source.source_version) ||
                !reader->ReadU64(&source.declaration_fingerprint)) {
                return false;
            }
            source.kind = static_cast<WorldPackageSourceKind>(kind);
        }
        if (!reader->ReadU8(&manifest->field_source_count) ||
            manifest->field_source_count > kWorldPackageMaxFieldSourceBindings) {
            return false;
        }
        for (std::size_t index = 0; index < manifest->field_source_count; ++index) {
            WorldPackageFieldSourceBinding& binding = manifest->field_sources[index];
            if (!reader->ReadU64(&binding.field_id) ||
                !reader->ReadU32(&binding.source_id) ||
                !reader->ReadU64(&binding.field_declaration_fingerprint)) {
                return false;
            }
        }
        return true;
    }

    [[nodiscard]] static ErrorCode Validate(
        const WorldPackageDraftDocument& document,
        std::string* error_message
    ) {
        if (document.draft_id == 0 || document.revision == 0 ||
            document.manifests.size() > kWorldPackageMaxManifests) {
            return Fail(
                ErrorCode::ERR_WORLD_PACKAGE_DRAFT_INVALID,
                "作者草稿文档标识、修订或清单数量无效",
                error_message
            );
        }
        WorldPackageLockResolver resolver;
        for (const WorldPackageManifest& manifest : document.manifests) {
            const ErrorCode code = resolver.AddManifest(manifest);
            if (code != ErrorCode::SUCCESS) {
                return Fail(
                    ErrorCode::ERR_WORLD_PACKAGE_DRAFT_INVALID,
                    "作者草稿文档包含无效或重复清单",
                    error_message
                );
            }
        }
        return ErrorCode::SUCCESS;
    }
};

struct WorldPackageDraftPersistReceipt {
    ErrorCode error_code = ErrorCode::SUCCESS;
    std::size_t bytes = 0;
    bool encoded = false;
    bool written = false;
    bool replaced = false;
    bool synced_file = false;   // fsync(tmp) 成功
    bool synced_dir = false;    // 目录 fsync 成功（仅在 replaced == true 后执行）
    // 跨进程文件锁状态。
    bool lock_acquired = false; // 跨进程锁获取成功
    bool lock_released = false; // 跨进程锁释放成功
    bool recovered     = false;  // 保存回执中保持 false。

    [[nodiscard]] bool Succeeded() const noexcept {
        return error_code == ErrorCode::SUCCESS && encoded && written && replaced;
    }
};

class WorldPackageDraftStore {
public:
    // 与 WorldPersistenceStore 一致的三个可选注入点。
    using ReplaceCallback = worldloom::core::FileReplaceCallback;
    using FlushCallback = worldloom::core::PersistenceFlushCallback;
    using DirectorySyncCallback = worldloom::core::PersistenceDirectorySyncCallback;
    // 跨进程锁注入点。
    using LockAcquireCallback = worldloom::core::PersistenceLockCallback;
    using LockReleaseCallback = worldloom::core::PersistenceLockCallback;

    // 显式释放填写回执，意外异常由基础层作用域自动清理。
    using LockScope = worldloom::core::PersistenceLockScope<WorldPackageDraftPersistReceipt>;

    [[nodiscard]] static WorldPackageDraftPersistReceipt SaveToFile(
        const WorldPackageDraftDocument& document,
        const std::string& path,
        std::vector<u8>* encoded_output = nullptr,
        const ReplaceCallback& replace_callback = {},
        const FlushCallback& flush_callback = {},
        const DirectorySyncCallback& dir_sync_callback = {},
        const LockAcquireCallback& lock_acquire_callback = {},
        const LockReleaseCallback& lock_release_callback = {}
    ) {
        WorldPackageDraftPersistReceipt receipt;
        if (path.empty()) {
            receipt.error_code = ErrorCode::ERR_WORLD_PACKAGE_DRAFT_WRITE_FAILED;
            return receipt;
        }

        LockScope scope;
        scope.acquire = &lock_acquire_callback;
        scope.release = &lock_release_callback;
        scope.lock_path = path + ".lock";
        if (!scope.Acquire(&receipt)) return receipt;

        std::vector<u8> encoded;
        std::string encode_error;
        const ErrorCode encode_code = WorldPackageDraftCodec::Encode(
            document, &encoded, &encode_error);
        receipt.bytes = encoded.size();
        receipt.error_code = encode_code;
        receipt.encoded = encode_code == ErrorCode::SUCCESS;
        if (receipt.encoded && encoded_output != nullptr) *encoded_output = encoded;
        if (encode_code == ErrorCode::SUCCESS) {
            worldloom::core::PersistEncodedFile(encoded, path,
                ErrorCode::ERR_WORLD_PACKAGE_DRAFT_WRITE_FAILED, &receipt,
                replace_callback, flush_callback, dir_sync_callback);
        }
        scope.Release(&receipt);
        return receipt;
    }

    [[nodiscard]] static ErrorCode LoadFromFile(
        const std::string& path,
        WorldPackageDraftDocument* output,
        std::string* error_message = nullptr
    ) {
        return LoadFromFileImpl(path, output, error_message, true);
    }

private:
    [[nodiscard]] static ErrorCode LoadFromFileImpl(
        const std::string& path,
        WorldPackageDraftDocument* output,
        std::string* error_message,
        bool recover
    ) {
        if (output == nullptr) {
            if (error_message != nullptr) *error_message = "作者草稿文档读取输出不能为空";
            return ErrorCode::ERR_WORLD_PACKAGE_DRAFT_INVALID;
        }
        if (path.empty()) {
            if (error_message != nullptr) *error_message = "作者草稿文档路径不能为空";
            return ErrorCode::ERR_WORLD_PACKAGE_DRAFT_READ_FAILED;
        }
        std::error_code lock_probe_error;
        const bool recover_tmp = recover && std::filesystem::exists(
            std::filesystem::path(path + ".tmp"), lock_probe_error) && !lock_probe_error;
        ScopedExclusiveLock file_lock(recover_tmp ? path + ".lock" : "");
        if (recover_tmp && !file_lock.Acquired()) {
            if (error_message != nullptr) *error_message = "作者草稿文档正在被其他操作使用";
            return ErrorCode::ERR_WORLD_PACKAGE_INSTALL_LOCK_ACQUIRE_FAILED;
        }
        // 断电恢复。若存在上次中断遗留的临时文件，优先从中恢复。
        const std::string tmp_path = path + ".tmp";
        std::error_code exists_ec;
        if (recover_tmp && std::filesystem::exists(std::filesystem::path(tmp_path), exists_ec) && !exists_ec) {
            WorldPackageDraftDocument candidate;
            std::string decode_error;
            const ErrorCode decode_code = LoadFromFileImpl(
                tmp_path,
                &candidate,
                &decode_error,
                false
            );
            if (decode_code == ErrorCode::SUCCESS) {
                const bool promoted = worldloom::core::AtomicReplaceFile(tmp_path, path);
                if (!promoted) {
                    if (error_message != nullptr) *error_message = "draft recovery failed to promote temporary file";
                    return ErrorCode::ERR_WORLD_PACKAGE_INSTALL_RECOVERY_FAILED;
                }
                std::error_code remove_ec;
                std::filesystem::remove(std::filesystem::path(tmp_path), remove_ec);
            } else {
                std::error_code remove_ec;
                std::filesystem::remove(std::filesystem::path(tmp_path), remove_ec);
            }
        }
        std::ifstream stream(path, std::ios::binary);
        if (!stream.is_open()) {
            if (error_message != nullptr) *error_message = "作者草稿文档无法打开";
            return ErrorCode::ERR_WORLD_PACKAGE_DRAFT_READ_FAILED;
        }
        try {
            std::vector<u8> encoded{
                std::istreambuf_iterator<char>(stream),
                std::istreambuf_iterator<char>()
            };
            if (!stream.eof() && stream.fail()) {
                if (error_message != nullptr) *error_message = "作者草稿文档读取流失败";
                return ErrorCode::ERR_WORLD_PACKAGE_DRAFT_READ_FAILED;
            }
            return WorldPackageDraftCodec::Decode(encoded, output, error_message);
        } catch (...) {
            if (error_message != nullptr) *error_message = "作者草稿文档读取分配失败";
            return ErrorCode::ERR_WORLD_PACKAGE_DRAFT_READ_FAILED;
        }
    }

};

} // namespace worldloom::package
