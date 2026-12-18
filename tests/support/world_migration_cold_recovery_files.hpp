#pragma once

#include "../../examples/migration-cold-recovery/file_host.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <span>
#include <string>
#include <vector>

namespace worldloom::tests::migration_cold_recovery {
using namespace worldloom::kernel;
using Code = ErrorCode;
namespace files = worldloom::examples::migration;

template<class Check>
void WriteClosed(const std::filesystem::path& path, std::span<const u8> bytes, Check check) {
    std::ofstream output(path, std::ios::binary | std::ios::trunc);
    check(output.is_open(), "实际二进制文件可打开写入");
    output.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    output.flush();
    check(output.good(), "实际原字节完整写入并刷新文件流");
    output.close();
    check(!output.fail(), "写入文件实际关闭成功");
}

struct SavedFileRecovery {
    const WorldColdRecoveredMigration* recovery;
    const WorldRuntime* source;
    const WorldRuntime* target;
    WorldCheckpoint source_cp, target_cp;
    WorldMigrationSourceDescriptor source_descriptor, target_descriptor;
    WorldMigrationRuntimeShape source_shape, target_shape;
    WorldMigrationLinkDocument link;
    std::vector<u8> plan;
    std::array<std::vector<u8>, 4> bytes;
    std::array<const u8*, 4> byte_addresses;

    explicit SavedFileRecovery(const files::MigrationRecoveredFiles& value)
        : recovery(value.Recovery()), source(recovery->SourceRuntime()), target(recovery->TargetRuntime()),
          source_cp(source->ExportCheckpoint()), target_cp(target->ExportCheckpoint()),
          source_descriptor(*recovery->SourceDescriptor()), target_descriptor(*recovery->TargetDescriptor()),
          source_shape(*recovery->SourceShape()), target_shape(*recovery->TargetShape()), link(*recovery->Link()),
          plan(recovery->PlanBytes().begin(), recovery->PlanBytes().end()) {
        for (std::size_t index = 0; index < bytes.size(); ++index) {
            bytes[index].assign(value.Bytes(index).begin(), value.Bytes(index).end());
            byte_addresses[index] = value.Bytes(index).data();
        }
    }
    bool Matches(const files::MigrationRecoveredFiles& value) const {
        if (!value.HasValue() || value.Recovery() != recovery || recovery->SourceRuntime() != source ||
            recovery->TargetRuntime() != target || source->ExportCheckpoint() != source_cp ||
            target->ExportCheckpoint() != target_cp || *recovery->SourceDescriptor() != source_descriptor ||
            *recovery->TargetDescriptor() != target_descriptor || *recovery->SourceShape() != source_shape ||
            *recovery->TargetShape() != target_shape || *recovery->Link() != link ||
            !std::equal(plan.begin(), plan.end(), recovery->PlanBytes().begin(), recovery->PlanBytes().end())) return false;
        for (std::size_t index = 0; index < bytes.size(); ++index)
            if (value.Bytes(index).data() != byte_addresses[index] ||
                !std::equal(bytes[index].begin(), bytes[index].end(), value.Bytes(index).begin(), value.Bytes(index).end()))
                return false;
        return true;
    }
};

template<class Check>
void FileRoundTrip(const WorldMigrationSource& source, const WorldMigrationSource& target,
    const WorldMigrationLink& link, std::span<const u8> plan,
    const WorldMigrationRuntimeShape& source_shape, const WorldMigrationInstallationView& source_installation,
    const WorldMigrationRuntimeShape& target_shape, const WorldMigrationInstallationView& target_installation,
    std::span<const u8> source_bytes, std::span<const u8> target_bytes, unsigned case_number, Check check) {
    const auto directory = std::filesystem::current_path() / ("cold2-files-" + std::to_string(case_number) + "-" +
        std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    check(std::filesystem::create_directory(directory), "真实文件场景使用新的独立工作目录");
    files::MigrationFileRequest request;
    request.source_kind = source.Describe()->kind;
    request.source = directory / (request.source_kind == WorldMigrationSourceKind::WLC1_DOCUMENT ? "source.wlc" : "source.wlj");
    request.target = directory / "target.wlj";
    request.link = directory / "link.wlm";
    request.plan = directory / "plan.raw";
    std::vector<u8> link_bytes;
    check(WorldMigrationLinkCodec::Encode(link, &link_bytes) == Code::SUCCESS, "实际WLM拥有型关联规范编码");
    const std::array<std::span<const u8>, 4> originals{source_bytes, target_bytes, link_bytes, plan};
    const std::array paths{request.source, request.target, request.link, request.plan};
    for (std::size_t index = 0; index < paths.size(); ++index) WriteClosed(paths[index], originals[index], check);
    files::MigrationRecoveredFiles output;
    auto recover = [&](const files::MigrationFileRequest& selected, const files::MigrationFileReadLimits& limits) {
        return files::MigrationFileHost::Recover(selected, source_shape, source_installation,
            target_shape, target_installation, &output, nullptr, limits);
    };
    files::MigrationFileReadLimits limits;
    limits.source.max_total_bytes = source_bytes.size();
    limits.source.max_frames = source.Describe()->journal ? source.Describe()->journal->frame_attempts : 1;
    limits.target.max_total_bytes = target_bytes.size();
    limits.target.max_frames = target.Describe()->journal->frame_attempts;
    limits.link_bytes = link_bytes.size();
    limits.plan_bytes = plan.size();
    check(recover(request, limits) == Code::SUCCESS && output.HasValue(),
        "四文件关闭重开及全部恰限读取后正式成对恢复");
    check(output.Recovery()->SourceRuntime()->ExportCheckpoint() == *source.Checkpoint() &&
        output.Recovery()->TargetRuntime()->ExportCheckpoint() == *target.Checkpoint() &&
        *output.Recovery()->SourceDescriptor() == *source.Describe() &&
        *output.Recovery()->TargetDescriptor() == *target.Describe() && *output.Recovery()->Link() == *link.Describe(),
        "真实文件流恢复末完整CP并保持迁移首帧关联和完整描述");
    for (std::size_t index = 0; index < originals.size(); ++index)
        check(std::equal(originals[index].begin(), originals[index].end(), output.Bytes(index).begin(), output.Bytes(index).end()),
            "文件宿主持有完整实际原档、目标原段、WLM及指定Plan原字节");
    for (unsigned axis = 0; axis < 4; ++axis) {
        auto small = limits;
        if (axis == 0) --small.source.max_total_bytes;
        if (axis == 1) --small.target.max_total_bytes;
        if (axis == 2) --small.link_bytes;
        if (axis == 3) --small.plan_bytes;
        const SavedFileRecovery saved(output);
        check(recover(request, small) == Code::ERR_WORLD_MIGRATION_CAPACITY_EXCEEDED && saved.Matches(output),
            "每份文件少一字节额度显式失败并保护非空旧对和全部原字节");
        check(recover(request, limits) == Code::SUCCESS, "修正文件额度后立即重试成功");
    }
    const SavedFileRecovery saved(output);
    auto missing = request;
    missing.plan = directory / "missing-plan.raw";
    check(recover(missing, limits) == Code::ERR_WORLD_MIGRATION_INVALID && saved.Matches(output),
        "真实文件打开失败保护完整共同输出");
    check(recover(request, limits) == Code::SUCCESS, "修正实际缺失路径后立即重试成功");
}
} // namespace worldloom::tests::migration_cold_recovery
