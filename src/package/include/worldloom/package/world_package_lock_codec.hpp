#pragma once

#include <worldloom/package/world_package_lock.hpp>
#include <worldloom/package/world_package_persistence_utils.hpp>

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

inline constexpr u32 kWorldPackageLockMagic = 0x314C5057u; // 小端字节为 "WPL1"
inline constexpr u32 kWorldPackageLockSchemaVersion = 2;
inline constexpr std::size_t kWorldPackageLockHeaderBytes = 24;
inline constexpr u64 kWorldPackageLockMaxPayloadBytes = 1ull * 1024ull * 1024ull;

// 这是已解析锁定集的持久化文档，不是可安装包或线缆格式。
// 条目顺序保留解析器给出的依赖加载顺序，指纹验证条目内容没有被替换。
struct WorldPackageLockDocument {
    u32 schema_version = kWorldPackageLockSchemaVersion;
    std::vector<WorldPackageLockEntry> entries;
    u64 fingerprint = 0;
};

class WorldPackageLockCodec {
public:
    [[nodiscard]] static ErrorCode Encode(
        const WorldPackageLockDocument& document,
        std::vector<u8>* output,
        std::string* error_message = nullptr
    ) {
        if (output == nullptr) {
            return Fail(
                ErrorCode::ERR_WORLD_PACKAGE_LOCK_INVALID,
                "世界包锁定文档编码输出不能为空",
                error_message
            );
        }
        if (document.schema_version != kWorldPackageLockSchemaVersion) {
            return Fail(
                ErrorCode::ERR_WORLD_PACKAGE_LOCK_VERSION,
                "世界包锁定文档版本不受当前编码器支持",
                error_message
            );
        }
        const ErrorCode valid = Validate(document, error_message);
        if (valid != ErrorCode::SUCCESS) return valid;

        try {
            ByteWriter payload;
            if (!payload.PutU64(static_cast<u64>(document.entries.size())) ||
                !payload.PutU64(document.fingerprint)) {
                return Fail(
                    ErrorCode::ERR_WORLD_PACKAGE_LOCK_INVALID,
                    "世界包锁定文档载荷无法编码",
                    error_message
                );
            }
            for (const WorldPackageLockEntry& entry : document.entries) {
                if (!WriteEntry(entry, &payload)) {
                    return Fail(
                        ErrorCode::ERR_WORLD_PACKAGE_LOCK_INVALID,
                        "世界包锁定条目无法编码",
                        error_message
                    );
                }
            }
            if (payload.bytes.size() > kWorldPackageLockMaxPayloadBytes) {
                return Fail(
                    ErrorCode::ERR_WORLD_PACKAGE_LOCK_INVALID,
                    "世界包锁定文档载荷超过允许大小",
                    error_message
                );
            }

            ByteWriter encoded;
            if (!encoded.PutU32(kWorldPackageLockMagic) ||
                !encoded.PutU32(document.schema_version) ||
                !encoded.PutU64(static_cast<u64>(payload.bytes.size())) ||
                !encoded.PutU64(Checksum(payload.bytes)) ||
                !encoded.PutBytes(payload.bytes)) {
                return Fail(
                    ErrorCode::ERR_WORLD_PACKAGE_LOCK_INVALID,
                    "世界包锁定文档头部无法编码",
                    error_message
                );
            }
            *output = std::move(encoded.bytes);
            return ErrorCode::SUCCESS;
        } catch (...) {
            return Fail(
                ErrorCode::ERR_WORLD_PACKAGE_LOCK_INVALID,
                "世界包锁定文档编码分配失败",
                error_message
            );
        }
    }

    [[nodiscard]] static ErrorCode Decode(
        std::span<const u8> input,
        WorldPackageLockDocument* output,
        std::string* error_message = nullptr
    ) {
        if (output == nullptr) {
            return Fail(
                ErrorCode::ERR_WORLD_PACKAGE_LOCK_INVALID,
                "世界包锁定文档解码输出不能为空",
                error_message
            );
        }
        try {
            if (input.size() < kWorldPackageLockHeaderBytes) {
                return Fail(
                    ErrorCode::ERR_WORLD_PACKAGE_LOCK_INVALID,
                    "世界包锁定文档头部不完整",
                    error_message
                );
            }

            ByteReader header(input.first(kWorldPackageLockHeaderBytes));
            u32 magic = 0;
            u32 version = 0;
            u64 payload_bytes = 0;
            u64 checksum = 0;
            if (!header.ReadU32(&magic) || !header.ReadU32(&version) ||
                !header.ReadU64(&payload_bytes) || !header.ReadU64(&checksum) ||
                !header.Done()) {
                return Fail(
                    ErrorCode::ERR_WORLD_PACKAGE_LOCK_INVALID,
                    "世界包锁定文档头部字段无法读取",
                    error_message
                );
            }
            if (magic != kWorldPackageLockMagic) {
                return Fail(
                    ErrorCode::ERR_WORLD_PACKAGE_LOCK_INVALID,
                    "世界包锁定文档魔数不匹配",
                    error_message
                );
            }
            if (version != kWorldPackageLockSchemaVersion) {
                return Fail(
                    ErrorCode::ERR_WORLD_PACKAGE_LOCK_VERSION,
                    "世界包锁定文档版本尚未支持",
                    error_message
                );
            }
            if (payload_bytes > kWorldPackageLockMaxPayloadBytes ||
                payload_bytes != static_cast<u64>(input.size() - kWorldPackageLockHeaderBytes)) {
                return Fail(
                    ErrorCode::ERR_WORLD_PACKAGE_LOCK_INVALID,
                    "世界包锁定文档载荷长度与头部不一致",
                    error_message
                );
            }
            const auto payload = input.subspan(kWorldPackageLockHeaderBytes);
            if (Checksum(payload) != checksum) {
                return Fail(
                    ErrorCode::ERR_WORLD_PACKAGE_LOCK_INVALID,
                    "世界包锁定文档校验值不匹配",
                    error_message
                );
            }

            WorldPackageLockDocument decoded;
            decoded.schema_version = version;
            ByteReader reader(payload);
            std::size_t count = 0;
            if (!reader.ReadCount(&count) || !reader.ReadU64(&decoded.fingerprint)) {
                return Fail(
                    ErrorCode::ERR_WORLD_PACKAGE_LOCK_INVALID,
                    "世界包锁定文档载荷字段缺失",
                    error_message
                );
            }
            decoded.entries.reserve(count);
            for (std::size_t index = 0; index < count; ++index) {
                WorldPackageLockEntry entry;
                if (!ReadEntry(&reader, &entry)) {
                    return Fail(
                        ErrorCode::ERR_WORLD_PACKAGE_LOCK_INVALID,
                        "世界包锁定条目字段缺失或无效",
                        error_message
                    );
                }
                decoded.entries.push_back(entry);
            }
            if (!reader.Done()) {
                return Fail(
                    ErrorCode::ERR_WORLD_PACKAGE_LOCK_INVALID,
                    "世界包锁定文档包含未声明的尾部数据",
                    error_message
                );
            }
            const ErrorCode valid = Validate(decoded, error_message);
            if (valid != ErrorCode::SUCCESS) return valid;
            *output = std::move(decoded);
            return ErrorCode::SUCCESS;
        } catch (...) {
            return Fail(
                ErrorCode::ERR_WORLD_PACKAGE_LOCK_INVALID,
                "世界包锁定文档解码分配失败",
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

    [[nodiscard]] static bool WriteEntry(
        const WorldPackageLockEntry& entry,
        ByteWriter* writer
    ) {
        return writer != nullptr && writer->PutU32(entry.package_id) &&
               writer->PutU32(entry.version.major) && writer->PutU32(entry.version.minor) &&
               writer->PutU32(entry.version.patch) && writer->PutU8(static_cast<u8>(entry.role)) &&
               writer->PutU64(entry.definition_version) &&
               writer->PutU64(entry.time_domain_version) &&
               writer->PutU64(entry.source_descriptor_fingerprint);
    }

    [[nodiscard]] static bool ReadEntry(
        ByteReader* reader,
        WorldPackageLockEntry* entry
    ) {
        if (reader == nullptr || entry == nullptr) return false;
        u8 role = 0;
        if (!reader->ReadU32(&entry->package_id) ||
            !reader->ReadVersion(&entry->version) || !reader->ReadU8(&role) ||
            !reader->ReadU64(&entry->definition_version) ||
            !reader->ReadU64(&entry->time_domain_version) ||
            !reader->ReadU64(&entry->source_descriptor_fingerprint)) {
            return false;
        }
        entry->role = static_cast<WorldPackageRole>(role);
        return true;
    }

    [[nodiscard]] static ErrorCode Validate(
        const WorldPackageLockDocument& document,
        std::string* error_message
    ) {
        if (document.entries.size() > kWorldPackageMaxManifests) {
            return Fail(
                ErrorCode::ERR_WORLD_PACKAGE_LOCK_INVALID,
                "世界包锁定条目超过容量上限",
                error_message
            );
        }
        for (std::size_t index = 0; index < document.entries.size(); ++index) {
            const WorldPackageLockEntry& entry = document.entries[index];
            const u8 role = static_cast<u8>(entry.role);
            if (entry.package_id == 0 || entry.definition_version == 0 ||
                entry.time_domain_version == 0 || entry.source_descriptor_fingerprint == 0 ||
                role < static_cast<u8>(WorldPackageRole::FOUNDATION) ||
                role > static_cast<u8>(WorldPackageRole::PRESENTATION)) {
                return Fail(
                    ErrorCode::ERR_WORLD_PACKAGE_LOCK_INVALID,
                    "世界包锁定条目元数据无效",
                    error_message
                );
            }
            for (std::size_t previous = 0; previous < index; ++previous) {
                if (document.entries[previous].package_id == entry.package_id) {
                    return Fail(
                        ErrorCode::ERR_WORLD_PACKAGE_LOCK_CONFLICT,
                        "世界包锁定条目标识重复",
                        error_message
                    );
                }
            }
        }
        if (document.fingerprint != ComputeWorldPackageLockFingerprint(
                std::span<const WorldPackageLockEntry>(
                    document.entries.data(),
                    document.entries.size()
                ))) {
            return Fail(
                ErrorCode::ERR_WORLD_PACKAGE_LOCK_INVALID,
                "世界包锁定指纹与条目内容不匹配",
                error_message
            );
        }
        return ErrorCode::SUCCESS;
    }
};

struct WorldPackageLockPersistReceipt {
    ErrorCode error_code = ErrorCode::SUCCESS;
    std::size_t bytes = 0;
    bool encoded = false;
    bool written = false;
    bool replaced = false;
    bool synced_file = false;   // fsync(tmp) 成功
    bool synced_dir = false;    // 目录 fsync 成功（仅在 replaced == true 后执行）
    // 跨进程文件锁状态。
    bool lock_acquired = false;
    bool lock_released = false;
    bool recovered     = false;  // 保存回执中保持 false。

    [[nodiscard]] bool Succeeded() const noexcept {
        return error_code == ErrorCode::SUCCESS && encoded && written && replaced;
    }
};

// 锁定文档通过公共文件替换阶段保存，回执分别记录写入、替换与同步。
class WorldPackageLockStore {
public:
    // 与 WorldPersistenceStore 一致的三个可选注入点。
    using ReplaceCallback = worldloom::core::FileReplaceCallback;
    using FlushCallback = worldloom::core::PersistenceFlushCallback;
    using DirectorySyncCallback = worldloom::core::PersistenceDirectorySyncCallback;

    using LockAcquireCallback = worldloom::core::PersistenceLockCallback;
    using LockReleaseCallback = worldloom::core::PersistenceLockCallback;

    // 显式释放填写回执，意外异常由基础层作用域自动清理。
    using LockScope = worldloom::core::PersistenceLockScope<WorldPackageLockPersistReceipt>;

    [[nodiscard]] static WorldPackageLockPersistReceipt SaveToFile(
        const WorldPackageLockDocument& document,
        const std::string& path,
        std::vector<u8>* encoded_output = nullptr,
        const ReplaceCallback& replace_callback = {},
        const FlushCallback& flush_callback = {},
        const DirectorySyncCallback& dir_sync_callback = {},
        const LockAcquireCallback& lock_acquire_callback = {},
        const LockReleaseCallback& lock_release_callback = {}
    ) {
        WorldPackageLockPersistReceipt receipt;
        if (path.empty()) {
            receipt.error_code = ErrorCode::ERR_WORLD_PACKAGE_LOCK_WRITE_FAILED;
            return receipt;
        }

        LockScope scope;
        scope.acquire = &lock_acquire_callback;
        scope.release = &lock_release_callback;
        scope.lock_path = path + ".lock";
        if (!scope.Acquire(&receipt)) return receipt;

        std::vector<u8> encoded;
        std::string encode_error;
        const ErrorCode encode_code = WorldPackageLockCodec::Encode(
            document, &encoded, &encode_error);
        receipt.bytes = encoded.size();
        receipt.error_code = encode_code;
        receipt.encoded = encode_code == ErrorCode::SUCCESS;
        if (receipt.encoded && encoded_output != nullptr) *encoded_output = encoded;
        if (encode_code == ErrorCode::SUCCESS) {
            worldloom::core::PersistEncodedFile(encoded, path,
                ErrorCode::ERR_WORLD_PACKAGE_LOCK_WRITE_FAILED, &receipt,
                replace_callback, flush_callback, dir_sync_callback);
        }
        scope.Release(&receipt);
        return receipt;
    }

    [[nodiscard]] static ErrorCode LoadFromFile(
        const std::string& path,
        WorldPackageLockDocument* output,
        std::string* error_message = nullptr
    ) {
        return LoadFromFileImpl(path, output, error_message, true);
    }

private:
    [[nodiscard]] static ErrorCode LoadFromFileImpl(
        const std::string& path,
        WorldPackageLockDocument* output,
        std::string* error_message,
        bool recover
    ) {
        if (output == nullptr) {
            if (error_message != nullptr) *error_message = "世界包锁定文档读取输出不能为空";
            return ErrorCode::ERR_WORLD_PACKAGE_LOCK_INVALID;
        }
        if (path.empty()) {
            if (error_message != nullptr) *error_message = "世界包锁定文档路径不能为空";
            return ErrorCode::ERR_WORLD_PACKAGE_LOCK_READ_FAILED;
        }
        std::error_code lock_probe_error;
        const bool recover_tmp = recover && std::filesystem::exists(
            std::filesystem::path(path + ".tmp"), lock_probe_error) && !lock_probe_error;
        ScopedExclusiveLock file_lock(recover_tmp ? path + ".lock" : "");
        if (recover_tmp && !file_lock.Acquired()) {
            if (error_message != nullptr) *error_message = "世界包锁定文档正在被其他操作使用";
            return ErrorCode::ERR_WORLD_PACKAGE_INSTALL_LOCK_ACQUIRE_FAILED;
        }
        // 断电恢复。若同目录存在 .tmp 且可解码，则提升为目标；
        // 否则删除残留临时文件，避免下次启动再尝试。
        const std::string tmp_path = path + ".tmp";
        std::error_code exists_ec;
        if (recover_tmp && std::filesystem::exists(std::filesystem::path(tmp_path), exists_ec) && !exists_ec) {
            WorldPackageLockDocument candidate;
            std::string decode_error;
            const ErrorCode decode_code = LoadFromFileImpl(tmp_path, &candidate, &decode_error, false);
            if (decode_code == ErrorCode::SUCCESS) {
                const bool promoted = worldloom::core::AtomicReplaceFile(tmp_path, path);
                if (!promoted) {
                    if (error_message != nullptr) *error_message = "lock recovery failed to promote temporary file";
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
            if (error_message != nullptr) *error_message = "世界包锁定文档无法打开";
            return ErrorCode::ERR_WORLD_PACKAGE_LOCK_READ_FAILED;
        }
        try {
            std::vector<u8> encoded{
                std::istreambuf_iterator<char>(stream),
                std::istreambuf_iterator<char>()
            };
            if (!stream.eof() && stream.fail()) {
                if (error_message != nullptr) *error_message = "世界包锁定文档读取流失败";
                return ErrorCode::ERR_WORLD_PACKAGE_LOCK_READ_FAILED;
            }
            return WorldPackageLockCodec::Decode(encoded, output, error_message);
        } catch (...) {
            if (error_message != nullptr) *error_message = "世界包锁定文档读取分配失败";
            return ErrorCode::ERR_WORLD_PACKAGE_LOCK_READ_FAILED;
        }
    }

};

} // namespace worldloom::package
