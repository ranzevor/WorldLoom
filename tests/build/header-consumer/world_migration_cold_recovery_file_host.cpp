#include <worldloom/kernel/world_migration_cold_recovery.hpp>

#include "../../support/world_migration_cold_recovery_failures.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <functional>
#include <iterator>
#include <span>
#include <stdexcept>
#include <vector>

namespace {
namespace cold = worldloom::tests::migration_cold_recovery;
namespace files = worldloom::examples::migration;
using namespace worldloom::kernel;
void Require(bool condition, const char* reason) {
    if (!condition) throw std::runtime_error(reason);
}
}

int main() {
    try {
        cold::RecoveryFixture fixture;
        const auto directory = std::filesystem::current_path() /
            ("migration-file-host-consumer-" +
             std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
        Require(std::filesystem::create_directory(directory), "独立文件宿主消费者创建原字节目录");
        files::MigrationFileRequest request;
        request.source_kind = fixture.scenario.source.Describe()->kind;
        request.source = directory / "source.wlc";
        request.target = directory / "target.wlj";
        request.link = directory / "link.wlm";
        request.plan = directory / "plan.raw";
        std::vector<u8> link_bytes;
        Require(WorldMigrationLinkCodec::Encode(fixture.link, &link_bytes) == ErrorCode::SUCCESS,
            "独立消费者正式编码关联WLM");
        const std::array paths{request.source, request.target, request.link, request.plan};
        const std::array<std::span<const u8>, 4> originals{
            fixture.source_bytes, fixture.target_bytes, link_bytes, fixture.scenario.plan_bytes};
        for (std::size_t index = 0; index < paths.size(); ++index)
            cold::WriteClosed(paths[index], originals[index], Require);
        files::MigrationFileReadLimits limits;
        limits.source.max_total_bytes = originals[0].size();
        limits.source.max_frames = 1;
        limits.target.max_total_bytes = originals[1].size();
        limits.target.max_frames = fixture.target.Describe()->journal->frame_attempts;
        limits.link_bytes = originals[2].size();
        limits.plan_bytes = originals[3].size();
        files::MigrationRecoveredFiles output;
        const auto recover = [&](const auto& selected) {
            return files::MigrationFileHost::Recover(selected, fixture.source_shape,
                std::cref(fixture.source_installation), fixture.target_shape,
                std::cref(fixture.target_installation), &output, nullptr, limits);
        };
        Require(recover(request) == ErrorCode::SUCCESS && output.HasValue(),
            "独立文件宿主从真实关闭的四文件恢复两实例");
        Require(output.Recovery()->SourceRuntime()->ExportCheckpoint() == fixture.source_cp &&
            output.Recovery()->TargetRuntime()->ExportCheckpoint() == fixture.scenario.target &&
            *output.Recovery()->Link() == *fixture.link.Describe(),
            "独立消费者完整source/target状态与原关联一致");
        for (std::size_t index = 0; index < originals.size(); ++index)
            Require(std::equal(originals[index].begin(), originals[index].end(),
                output.Bytes(index).begin(), output.Bytes(index).end()),
                "独立文件宿主持有四份完整原字节");
        const cold::SavedFileRecovery previous(output);
        auto missing = request;
        missing.link = directory / "unavailable.wlm";
        Require(recover(missing) == ErrorCode::ERR_WORLD_MIGRATION_INVALID && previous.Matches(output),
            "缺失关联文件不改写非空旧两端和四份原字节");
        Require(recover(request) == ErrorCode::SUCCESS && output.HasValue(),
            "原关联文件恢复后同一输出立即重试成功");
        std::puts("world_migration_cold_recovery_file_host_consumer status=passed");
        return 0;
    } catch (const std::exception& error) {
        std::fprintf(stderr, "%s\n", error.what());
        return 1;
    }
}
