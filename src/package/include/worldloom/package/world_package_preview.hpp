#pragma once

#include <worldloom/core/error_codes.hpp>
#include <worldloom/core/types.hpp>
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

using worldloom::core::ErrorCode;
using worldloom::core::u8;
using worldloom::core::u32;
using worldloom::core::u64;

inline constexpr u32 kWorldPackagePreviewMagic = 0x31505057u; // 小端字节为 "WPP1"
inline constexpr u32 kWorldPackagePreviewSchemaVersion = 1;
inline constexpr std::size_t kWorldPackagePreviewHeaderBytes = 24;
inline constexpr u64 kWorldPackagePreviewMaxPayloadBytes = 16ull * 1024ull;
inline constexpr std::size_t kWorldPackagePreviewMaxQueries = 128;

// 作者检查点的草稿、锁定与观察阶段。
enum class WorldPackagePreviewPhase : u8 {
    DRAFT = 1,
    LOCKED = 2,
    OBSERVED = 3
};

// 作者预览检查点把一次可重复预览绑定到锁定集和世界定义版本。
// scenario_seed 可以为零（表示采用宿主的默认场景种子）；其余身份和
// 版本字段必须有效。查询标识按升序保存，避免同一集合产生多个字节表示。
struct WorldPackagePreviewCheckpoint {
    u32 schema_version = kWorldPackagePreviewSchemaVersion;
    u64 lock_fingerprint = 0;
    u64 scenario_seed = 0;
    u64 world_id = 0;
    u64 branch_id = 0;
    u32 time_domain = 0;
    u64 definition_version = 0;
    u64 time_domain_version = 0;
    u64 preview_revision = 0;
    WorldPackagePreviewPhase phase = WorldPackagePreviewPhase::DRAFT;
    std::vector<u64> retained_query_ids = std::vector<u64>(0);
};

class WorldPackagePreviewCodec {
public:
    [[nodiscard]] static ErrorCode Encode(
        const WorldPackagePreviewCheckpoint& checkpoint,
        std::vector<u8>* output,
        std::string* error_message = nullptr
    ) {
        if (output == nullptr) {
            return Fail(
                ErrorCode::ERR_WORLD_PACKAGE_PREVIEW_INVALID,
                "世界包预览检查点编码输出不能为空",
                error_message
            );
        }
        if (checkpoint.schema_version != kWorldPackagePreviewSchemaVersion) {
            return Fail(
                ErrorCode::ERR_WORLD_PACKAGE_PREVIEW_VERSION,
                "世界包预览检查点版本不受当前编码器支持",
                error_message
            );
        }
        const ErrorCode valid = Validate(checkpoint, error_message);
        if (valid != ErrorCode::SUCCESS) return valid;

        try {
            ByteWriter payload;
            if (!payload.PutU64(checkpoint.lock_fingerprint) ||
                !payload.PutU64(checkpoint.scenario_seed) ||
                !payload.PutU64(checkpoint.world_id) ||
                !payload.PutU64(checkpoint.branch_id) ||
                !payload.PutU32(checkpoint.time_domain) ||
                !payload.PutU64(checkpoint.definition_version) ||
                !payload.PutU64(checkpoint.time_domain_version) ||
                !payload.PutU64(checkpoint.preview_revision) ||
                !payload.PutU8(static_cast<u8>(checkpoint.phase)) ||
                !payload.PutU64(static_cast<u64>(checkpoint.retained_query_ids.size()))) {
                return Fail(
                    ErrorCode::ERR_WORLD_PACKAGE_PREVIEW_INVALID,
                    "世界包预览检查点载荷无法编码",
                    error_message
                );
            }
            for (const u64 query_id : checkpoint.retained_query_ids) {
                if (!payload.PutU64(query_id)) {
                    return Fail(
                        ErrorCode::ERR_WORLD_PACKAGE_PREVIEW_INVALID,
                        "世界包预览查询标识无法编码",
                        error_message
                    );
                }
            }
            if (payload.bytes.size() > kWorldPackagePreviewMaxPayloadBytes) {
                return Fail(
                    ErrorCode::ERR_WORLD_PACKAGE_PREVIEW_INVALID,
                    "世界包预览检查点载荷超过允许大小",
                    error_message
                );
            }

            ByteWriter encoded;
            if (!encoded.PutU32(kWorldPackagePreviewMagic) ||
                !encoded.PutU32(checkpoint.schema_version) ||
                !encoded.PutU64(static_cast<u64>(payload.bytes.size())) ||
                !encoded.PutU64(Checksum(payload.bytes)) ||
                !encoded.PutBytes(payload.bytes)) {
                return Fail(
                    ErrorCode::ERR_WORLD_PACKAGE_PREVIEW_INVALID,
                    "世界包预览检查点头部无法编码",
                    error_message
                );
            }
            *output = std::move(encoded.bytes);
            return ErrorCode::SUCCESS;
        } catch (...) {
            return Fail(
                ErrorCode::ERR_WORLD_PACKAGE_PREVIEW_INVALID,
                "世界包预览检查点编码分配失败",
                error_message
            );
        }
    }

    [[nodiscard]] static ErrorCode Decode(
        std::span<const u8> input,
        WorldPackagePreviewCheckpoint* output,
        std::string* error_message = nullptr
    ) {
        if (output == nullptr) {
            return Fail(
                ErrorCode::ERR_WORLD_PACKAGE_PREVIEW_INVALID,
                "世界包预览检查点解码输出不能为空",
                error_message
            );
        }
        try {
            if (input.size() < kWorldPackagePreviewHeaderBytes) {
                return Fail(
                    ErrorCode::ERR_WORLD_PACKAGE_PREVIEW_INVALID,
                    "世界包预览检查点头部不完整",
                    error_message
                );
            }

            ByteReader header(input.first(kWorldPackagePreviewHeaderBytes));
            u32 magic = 0;
            u32 version = 0;
            u64 payload_bytes = 0;
            u64 checksum = 0;
            if (!header.ReadU32(&magic) || !header.ReadU32(&version) ||
                !header.ReadU64(&payload_bytes) || !header.ReadU64(&checksum) ||
                !header.Done()) {
                return Fail(
                    ErrorCode::ERR_WORLD_PACKAGE_PREVIEW_INVALID,
                    "世界包预览检查点头部字段无法读取",
                    error_message
                );
            }
            if (magic != kWorldPackagePreviewMagic) {
                return Fail(
                    ErrorCode::ERR_WORLD_PACKAGE_PREVIEW_INVALID,
                    "世界包预览检查点魔数不匹配",
                    error_message
                );
            }
            if (version != kWorldPackagePreviewSchemaVersion) {
                return Fail(
                    ErrorCode::ERR_WORLD_PACKAGE_PREVIEW_VERSION,
                    "世界包预览检查点版本尚未支持",
                    error_message
                );
            }
            if (payload_bytes > kWorldPackagePreviewMaxPayloadBytes ||
                payload_bytes != static_cast<u64>(input.size() - kWorldPackagePreviewHeaderBytes)) {
                return Fail(
                    ErrorCode::ERR_WORLD_PACKAGE_PREVIEW_INVALID,
                    "世界包预览检查点载荷长度与头部不一致",
                    error_message
                );
            }
            const auto payload = input.subspan(kWorldPackagePreviewHeaderBytes);
            if (Checksum(payload) != checksum) {
                return Fail(
                    ErrorCode::ERR_WORLD_PACKAGE_PREVIEW_INVALID,
                    "世界包预览检查点校验值不匹配",
                    error_message
                );
            }

            WorldPackagePreviewCheckpoint decoded;
            decoded.schema_version = version;
            ByteReader reader(payload);
            u8 phase = 0;
            std::size_t query_count = 0;
            if (!reader.ReadU64(&decoded.lock_fingerprint) ||
                !reader.ReadU64(&decoded.scenario_seed) ||
                !reader.ReadU64(&decoded.world_id) ||
                !reader.ReadU64(&decoded.branch_id) ||
                !reader.ReadU32(&decoded.time_domain) ||
                !reader.ReadU64(&decoded.definition_version) ||
                !reader.ReadU64(&decoded.time_domain_version) ||
                !reader.ReadU64(&decoded.preview_revision) ||
                !reader.ReadU8(&phase) || !reader.ReadCount(&query_count)) {
                return Fail(
                    ErrorCode::ERR_WORLD_PACKAGE_PREVIEW_INVALID,
                    "世界包预览检查点载荷字段缺失",
                    error_message
                );
            }
            decoded.phase = static_cast<WorldPackagePreviewPhase>(phase);
            decoded.retained_query_ids.reserve(query_count);
            for (std::size_t index = 0; index < query_count; ++index) {
                u64 query_id = 0;
                if (!reader.ReadU64(&query_id)) {
                    return Fail(
                        ErrorCode::ERR_WORLD_PACKAGE_PREVIEW_INVALID,
                        "世界包预览查询标识字段缺失",
                        error_message
                    );
                }
                decoded.retained_query_ids.push_back(query_id);
            }
            if (!reader.Done()) {
                return Fail(
                    ErrorCode::ERR_WORLD_PACKAGE_PREVIEW_INVALID,
                    "世界包预览检查点包含未声明的尾部数据",
                    error_message
                );
            }
            const ErrorCode valid = Validate(decoded, error_message);
            if (valid != ErrorCode::SUCCESS) return valid;
            *output = std::move(decoded);
            return ErrorCode::SUCCESS;
        } catch (...) {
            return Fail(
                ErrorCode::ERR_WORLD_PACKAGE_PREVIEW_INVALID,
                "世界包预览检查点解码分配失败",
                error_message
            );
        }
    }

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
                encoded > kWorldPackagePreviewMaxQueries ||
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

    [[nodiscard]] static ErrorCode Validate(
        const WorldPackagePreviewCheckpoint& checkpoint,
        std::string* error_message
    ) {
        if (checkpoint.lock_fingerprint == 0 || checkpoint.world_id == 0 ||
            checkpoint.branch_id == 0 || checkpoint.time_domain == 0 ||
            checkpoint.definition_version == 0 ||
            checkpoint.time_domain_version == 0) {
            return Fail(
                ErrorCode::ERR_WORLD_PACKAGE_PREVIEW_INVALID,
                "世界包预览检查点缺少锁定指纹、世界身份或版本元数据",
                error_message
            );
        }
        const u8 phase = static_cast<u8>(checkpoint.phase);
        if (phase < static_cast<u8>(WorldPackagePreviewPhase::DRAFT) ||
            phase > static_cast<u8>(WorldPackagePreviewPhase::OBSERVED)) {
            return Fail(
                ErrorCode::ERR_WORLD_PACKAGE_PREVIEW_INVALID,
                "世界包预览检查点阶段无效",
                error_message
            );
        }
        if (checkpoint.retained_query_ids.size() > kWorldPackagePreviewMaxQueries) {
            return Fail(
                ErrorCode::ERR_WORLD_PACKAGE_PREVIEW_INVALID,
                "世界包预览保留查询超过容量上限",
                error_message
            );
        }
        for (std::size_t index = 0; index < checkpoint.retained_query_ids.size(); ++index) {
            const u64 query_id = checkpoint.retained_query_ids[index];
            if (query_id == 0 ||
                (index > 0 && checkpoint.retained_query_ids[index - 1] >= query_id)) {
                return Fail(
                    ErrorCode::ERR_WORLD_PACKAGE_PREVIEW_INVALID,
                    "世界包预览查询标识必须为非零且严格升序",
                    error_message
                );
            }
        }
        return ErrorCode::SUCCESS;
    }
};

struct WorldPackagePreviewPersistReceipt {
    ErrorCode error_code = ErrorCode::SUCCESS;
    std::size_t bytes = 0;
    bool encoded = false;
    bool written = false;
    bool replaced = false;
    bool synced_file = false;   // fsync(tmp) 成功
    bool synced_dir = false;    // 目录 fsync 成功（仅在 replaced == true 后执行）
    // 跨进程文件锁状态。
    bool lock_acquired = false;  // 保存前 AcquireExclusiveLock 成功
    bool lock_released = false;  // 保存后 ReleaseExclusiveLock 成功（含异常路径）
    bool recovered     = false;  // 保存回执中保持 false。

    [[nodiscard]] bool Succeeded() const noexcept {
        return error_code == ErrorCode::SUCCESS && encoded && written && replaced;
    }
};

// 预览文档通过公共文件替换阶段保存，回执分别记录写入、替换与同步。
class WorldPackagePreviewStore {
public:
    // 与 WorldPersistenceStore 一致的三个可选注入点。
    using ReplaceCallback = worldloom::core::FileReplaceCallback;
    using FlushCallback = worldloom::core::PersistenceFlushCallback;
    using DirectorySyncCallback = worldloom::core::PersistenceDirectorySyncCallback;
    // 跨进程锁注入点。
    using LockAcquireCallback = worldloom::core::PersistenceLockCallback;
    using LockReleaseCallback = worldloom::core::PersistenceLockCallback;

    // 显式释放填写回执，意外异常由基础层作用域自动清理。
    using LockScope = worldloom::core::PersistenceLockScope<WorldPackagePreviewPersistReceipt>;

    [[nodiscard]] static WorldPackagePreviewPersistReceipt SaveToFile(
        const WorldPackagePreviewCheckpoint& checkpoint,
        const std::string& path,
        std::vector<u8>* encoded_output = nullptr,
        const ReplaceCallback& replace_callback = {},
        const FlushCallback& flush_callback = {},
        const DirectorySyncCallback& dir_sync_callback = {},
        const LockAcquireCallback& lock_acquire_callback = {},
        const LockReleaseCallback& lock_release_callback = {}
    ) {
        WorldPackagePreviewPersistReceipt receipt;
        if (path.empty()) {
            receipt.error_code = ErrorCode::ERR_WORLD_PACKAGE_PREVIEW_WRITE_FAILED;
            return receipt;
        }

        LockScope scope;
        scope.acquire = &lock_acquire_callback;
        scope.release = &lock_release_callback;
        scope.lock_path = path + ".lock";
        if (!scope.Acquire(&receipt)) return receipt;

        std::vector<u8> encoded;
        std::string encode_error;
        const ErrorCode encode_code = WorldPackagePreviewCodec::Encode(
            checkpoint, &encoded, &encode_error);
        receipt.bytes = encoded.size();
        receipt.error_code = encode_code;
        receipt.encoded = encode_code == ErrorCode::SUCCESS;
        if (receipt.encoded && encoded_output != nullptr) *encoded_output = encoded;
        if (encode_code == ErrorCode::SUCCESS) {
            worldloom::core::PersistEncodedFile(encoded, path,
                ErrorCode::ERR_WORLD_PACKAGE_PREVIEW_WRITE_FAILED, &receipt,
                replace_callback, flush_callback, dir_sync_callback);
        }
        scope.Release(&receipt);
        return receipt;
    }

    [[nodiscard]] static ErrorCode LoadFromFile(
        const std::string& path,
        WorldPackagePreviewCheckpoint* output,
        std::string* error_message = nullptr
    ) {
        return LoadFromFileImpl(path, output, error_message, true);
    }

private:
    [[nodiscard]] static ErrorCode LoadFromFileImpl(
        const std::string& path,
        WorldPackagePreviewCheckpoint* output,
        std::string* error_message,
        bool recover
    ) {
        if (output == nullptr) {
            if (error_message != nullptr) {
                *error_message = "世界包预览检查点读取输出不能为空";
            }
            return ErrorCode::ERR_WORLD_PACKAGE_PREVIEW_INVALID;
        }
        if (path.empty()) {
            if (error_message != nullptr) *error_message = "世界包预览检查点路径不能为空";
            return ErrorCode::ERR_WORLD_PACKAGE_PREVIEW_READ_FAILED;
        }
        std::error_code lock_probe_error;
        const bool recover_tmp = recover && std::filesystem::exists(
            std::filesystem::path(path + ".tmp"), lock_probe_error) && !lock_probe_error;
        ScopedExclusiveLock file_lock(recover_tmp ? path + ".lock" : "");
        if (recover_tmp && !file_lock.Acquired()) {
            if (error_message != nullptr) *error_message = "世界包预览检查点正在被其他操作使用";
            return ErrorCode::ERR_WORLD_PACKAGE_INSTALL_LOCK_ACQUIRE_FAILED;
        }

        // 断电恢复。残留 .tmp 若可完整解码，提升为目标文件；
        // 解码失败则删除该临时兄弟文件，交由主路径读取既有目标。
        const std::string tmp_path = path + ".tmp";
        std::error_code exists_ec;
        if (recover_tmp && std::filesystem::exists(std::filesystem::path(tmp_path), exists_ec) && !exists_ec) {
            WorldPackagePreviewCheckpoint candidate;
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
                    if (error_message != nullptr) *error_message = "preview recovery failed to promote temporary file";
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
            if (error_message != nullptr) *error_message = "世界包预览检查点无法打开";
            return ErrorCode::ERR_WORLD_PACKAGE_PREVIEW_READ_FAILED;
        }
        try {
            std::vector<u8> encoded{
                std::istreambuf_iterator<char>(stream),
                std::istreambuf_iterator<char>()
            };
            if (!stream.eof() && stream.fail()) {
                if (error_message != nullptr) {
                    *error_message = "世界包预览检查点读取流失败";
                }
                return ErrorCode::ERR_WORLD_PACKAGE_PREVIEW_READ_FAILED;
            }
            const ErrorCode decode_code = WorldPackagePreviewCodec::Decode(
                encoded,
                output,
                error_message
            );
            return decode_code;
        } catch (...) {
            if (error_message != nullptr) {
                *error_message = "世界包预览检查点读取分配失败";
            }
            return ErrorCode::ERR_WORLD_PACKAGE_PREVIEW_READ_FAILED;
        }
    }

};

} // namespace worldloom::package
