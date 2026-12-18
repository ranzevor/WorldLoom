#pragma once

#include <worldloom/kernel/world_migration_cold_recovery.hpp>

#include <array>
#include <filesystem>
#include <fstream>
#include <istream>
#include <limits>
#include <memory>
#include <new>
#include <span>
#include <string>
#include <vector>

namespace worldloom::examples::migration {
using namespace worldloom::kernel;

struct MigrationFileRequest {
    ~MigrationFileRequest() = default;
    WorldMigrationSourceKind source_kind = WorldMigrationSourceKind::WLC1_DOCUMENT;
    std::filesystem::path source, target, link, plan;
};

struct MigrationFileReadLimits {
    WorldMigrationSourceReadOptions source, target;
    u64 link_bytes = 16ull * 1024 * 1024 + kWorldMigrationLinkHeaderBytes;
    u64 plan_bytes = 16ull * 1024 * 1024;
    WorldMigrationCodecOptions codec;
};

class MigrationFileHost;

class MigrationRecoveredFiles {
    struct Payload {
        WorldColdRecoveredMigration recovery;
        std::array<std::vector<u8>, 4> bytes;
    };
public:
    MigrationRecoveredFiles() noexcept = default;
    ~MigrationRecoveredFiles() = default;
    MigrationRecoveredFiles(const MigrationRecoveredFiles&) = delete;
    MigrationRecoveredFiles& operator=(const MigrationRecoveredFiles&) = delete;
    [[nodiscard]] bool HasValue() const noexcept { return payload_ != nullptr; }
    void Swap(MigrationRecoveredFiles& other) noexcept { payload_.swap(other.payload_); }
    [[nodiscard]] WorldColdRecoveredMigration* Recovery() noexcept { return payload_ ? &payload_->recovery : nullptr; }
    [[nodiscard]] const WorldColdRecoveredMigration* Recovery() const noexcept {
        return payload_ ? &payload_->recovery : nullptr;
    }
    // 顺序为source、target、WLM、Plan；越界返回空视图。
    [[nodiscard]] std::span<const u8> Bytes(std::size_t index) const noexcept {
        return payload_ && index < payload_->bytes.size() ? std::span<const u8>(payload_->bytes[index]) : std::span<const u8>{};
    }
private:
    std::unique_ptr<Payload> payload_;
    friend class MigrationFileHost;
};

class MigrationFileHost {
    using Code = ErrorCode;
public:
    // 同步借用当前流位置；失败保持旧字节，不回退已读位置，调用者关闭流。
    // 原字节存储为O(max_bytes)，读取使用固定块；正常EOF异常保留最后一次实际读取。
    [[nodiscard]] static Code ReadBoundedBytes(std::istream& input, u64 max_bytes,
        std::vector<u8>* output, std::string* error = nullptr) {
        try {
            if (!output || max_bytes == 0 || max_bytes > kWorldMigrationSourceMaxBytes ||
                max_bytes > std::numeric_limits<std::size_t>::max() || !input.good())
                return Fail(Code::ERR_WORLD_MIGRATION_INVALID, "文件读取额度、输出或流状态无效", error);
            std::vector<u8> candidate(0);
            std::array<char, 4096> block{};
            for (;;) {
                try {
                    input.read(block.data(), static_cast<std::streamsize>(block.size()));
                } catch (const std::ios_base::failure&) {
                    if (!input.eof() || input.bad())
                        return Fail(Code::ERR_WORLD_MIGRATION_INVALID, "文件读取失败", error);
                }
                const auto count = input.gcount();
                if (input.bad() || (input.fail() && !input.eof()) || count < 0 ||
                    count > static_cast<std::streamsize>(block.size()))
                    return Fail(Code::ERR_WORLD_MIGRATION_INVALID, "文件读取失败", error);
                const auto size = static_cast<std::size_t>(count);
                if (size > max_bytes - candidate.size())
                    return Fail(Code::ERR_WORLD_MIGRATION_CAPACITY_EXCEEDED, "文件超过读取字节额度", error);
                const auto* begin = reinterpret_cast<const u8*>(block.data());
                candidate.insert(candidate.end(), begin, begin + size);
                if (input.eof()) break;
                if (size == 0) return Fail(Code::ERR_WORLD_MIGRATION_INVALID, "文件流未推进", error);
            }
            output->swap(candidate);
            return Code::SUCCESS;
        } catch (const std::bad_alloc&) {
            return Fail(Code::ERR_WORLD_ALLOCATION_FAILED, "文件原字节读取分配失败", error);
        } catch (...) {
            return Fail(Code::ERR_WORLD_MIGRATION_INVALID, "文件原字节读取失败", error);
        }
    }

    // 四路径与两侧安装由宿主显式选择；所有文件及候选成功后共同交换。
    // 单所有者调用，输入文件保持稳定；形状可借用旧输出，诊断须独立。
    [[nodiscard]] static Code Recover(const MigrationFileRequest& request,
        const WorldMigrationRuntimeShape& source_shape, const WorldMigrationInstallationView& source_installation,
        const WorldMigrationRuntimeShape& target_shape, const WorldMigrationInstallationView& target_installation,
        MigrationRecoveredFiles* output, std::string* error = nullptr, const MigrationFileReadLimits& limits = {}) {
        try {
            if (!output || (request.source_kind != WorldMigrationSourceKind::WLC1_DOCUMENT &&
                request.source_kind != WorldMigrationSourceKind::WLJ1_SEGMENT) ||
                limits.source.max_total_bytes == 0 || limits.target.max_total_bytes == 0 ||
                limits.source.max_frames == 0 || limits.target.max_frames == 0 ||
                limits.link_bytes == 0 || limits.plan_bytes == 0)
                return Fail(Code::ERR_WORLD_MIGRATION_INVALID, "文件恢复输出、来源种类或读取额度无效", error);
            MigrationRecoveredFiles candidate;
            candidate.payload_ = std::make_unique<MigrationRecoveredFiles::Payload>();
            auto& bytes = candidate.payload_->bytes;
            const std::array paths{&request.source, &request.target, &request.link, &request.plan};
            const std::array budgets{limits.source.max_total_bytes, limits.target.max_total_bytes,
                limits.link_bytes, limits.plan_bytes};
            for (std::size_t index = 0; index < paths.size(); ++index) {
                const auto code = ReadFile(*paths[index], budgets[index], &bytes[index], error);
                if (code != Code::SUCCESS) return code;
            }
            WorldMigrationSource source, target;
            auto code = CaptureFile(request.source, request.source_kind, limits.source, &source, error);
            if (code != Code::SUCCESS) return code;
            code = CaptureFile(request.target, WorldMigrationSourceKind::WLJ1_SEGMENT, limits.target, &target, error);
            if (code != Code::SUCCESS) return code;
            if (!Matches(bytes[0], *source.Describe()) || !Matches(bytes[1], *target.Describe()))
                return Fail(Code::ERR_WORLD_MIGRATION_BINDING_MISMATCH, "文件原字节与重新捕获结果不同", error);
            WorldMigrationLink link;
            code = WorldMigrationLinkCodec::Decode(bytes[2], &link, error, limits.codec);
            if (code != Code::SUCCESS) return code;
            code = WorldMigrationColdRecovery::Prepare(source, target, link, bytes[3], source_shape,
                source_installation, target_shape, target_installation, &candidate.payload_->recovery, error, limits.codec);
            if (code != Code::SUCCESS) return code;
            output->Swap(candidate);
            return Code::SUCCESS;
        } catch (const std::bad_alloc&) {
            return Fail(Code::ERR_WORLD_ALLOCATION_FAILED, "文件恢复准备分配失败", error);
        } catch (...) {
            return Fail(Code::ERR_WORLD_MIGRATION_INVALID, "文件恢复准备失败", error);
        }
    }
private:
    static Code Fail(Code code, const char* reason, std::string* error) {
        if (error) *error = reason;
        return code;
    }
    static bool Matches(std::span<const u8> bytes, const WorldMigrationSourceDescriptor& captured) {
        return bytes.size() == captured.actual_bytes && SHA256::Hash(bytes) == captured.actual_sha256;
    }
    static Code Close(std::ifstream& input, std::string* error) {
        input.clear();
        input.close();
        return input.fail() ? Fail(Code::ERR_WORLD_MIGRATION_INVALID, "文件关闭失败", error) : Code::SUCCESS;
    }
    static Code ReadFile(const std::filesystem::path& path, u64 budget, std::vector<u8>* bytes, std::string* error) {
        std::ifstream input(path, std::ios::binary);
        if (!input.is_open()) return Fail(Code::ERR_WORLD_MIGRATION_INVALID, "恢复文件无法打开", error);
        const auto code = ReadBoundedBytes(input, budget, bytes, error);
        return code == Code::SUCCESS ? Close(input, error) : code;
    }
    static Code CaptureFile(const std::filesystem::path& path, WorldMigrationSourceKind kind,
        const WorldMigrationSourceReadOptions& options, WorldMigrationSource* source, std::string* error) {
        std::ifstream input(path, std::ios::binary);
        if (!input.is_open()) return Fail(Code::ERR_WORLD_MIGRATION_INVALID, "来源文件无法重新打开", error);
        const auto code = kind == WorldMigrationSourceKind::WLC1_DOCUMENT ?
            WorldMigrationSourceCapture::CaptureCheckpointFromStream(input, source, error, options) :
            WorldMigrationSourceCapture::CaptureJournalFromStream(input, source, error, options);
        return code == Code::SUCCESS ? Close(input, error) : code;
    }
};
} // namespace worldloom::examples::migration
