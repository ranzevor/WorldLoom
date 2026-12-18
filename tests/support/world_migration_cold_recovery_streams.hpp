#pragma once

#include "world_migration_cold_recovery_failures.hpp"
#include "world_migration_cold_recovery_files.hpp"

#include <algorithm>
#include <array>
#include <cstring>
#include <ios>
#include <istream>
#include <sstream>
#include <stdexcept>
#include <streambuf>
#include <string>
#include <vector>

namespace worldloom::tests::migration_cold_recovery {

inline std::string BinaryString(std::span<const u8> bytes) {
    if (bytes.empty()) return std::string(0, '\0');
    return {reinterpret_cast<const char*>(bytes.data()), bytes.size()};
}

class FaultAfterBlock : public std::streambuf {
    unsigned blocks_ = 0;
protected:
    std::streamsize xsgetn(char* destination, std::streamsize count) override {
        if (blocks_++ != 0) throw std::ios_base::failure("实际streambuf读取故障");
        std::memset(destination, 0x51, static_cast<std::size_t>(count));
        return count;
    }
};

template<class Check>
void RawStreamFailures(Check check) {
    const std::vector<u8> original{1, 0, 255, 4};
    for (unsigned size : {0u, 1u, 4095u, 4096u, 4097u, 8193u}) {
        std::string bytes(size, 'x');
        if (size > 1) bytes[1] = '\0';
        for (bool throwing_eof : {false, true}) {
            std::istringstream stream(bytes, std::ios::binary);
            if (throwing_eof) stream.exceptions(std::ios::eofbit | std::ios::failbit | std::ios::badbit);
            auto output = original;
            check(files::MigrationFileHost::ReadBoundedBytes(stream, std::max<unsigned>(size, 1), &output) == Code::SUCCESS &&
                BinaryString(output) == bytes, "有界读取在块边界、空流及正常EOF异常下保持完整二进制字节");
        }
        if (size > 1) {
            auto output = original;
            std::istringstream stream(bytes, std::ios::binary);
            check(files::MigrationFileHost::ReadBoundedBytes(stream, size - 1, &output) ==
                Code::ERR_WORLD_MIGRATION_CAPACITY_EXCEEDED && output == original,
                "原字节少一额度拒绝且保护非空旧字节");
        }
    }
    for (bool throwing : {false, true}) {
        FaultAfterBlock buffer;
        std::istream stream(&buffer);
        if (throwing) stream.exceptions(std::ios::badbit);
        auto output = original;
        check(files::MigrationFileHost::ReadBoundedBytes(stream, 8193, &output) == Code::ERR_WORLD_MIGRATION_INVALID &&
            output == original && stream.bad(), "真实读取完成一块后故障拒绝且保持旧输出");
    }
    for (auto state : {std::ios::failbit, std::ios::badbit, std::ios::eofbit}) {
        std::istringstream stream("nonempty", std::ios::binary);
        stream.setstate(state);
        auto output = original;
        check(files::MigrationFileHost::ReadBoundedBytes(stream, 8, &output) == Code::ERR_WORLD_MIGRATION_INVALID &&
            output == original, "预置流失败不能当成正常空文件");
    }
}

template<class Check>
void AllPositionTruncation(Check check) {
    RecoveryFixture fixture;
    WorldMigrationSource captured;
    rich::Good(WorldMigrationSourceCapture::CaptureCheckpoint(fixture.scenario.source_raw, &captured), "截断控制的非空旧来源");
    const migration_execution_schema2::SavedSource old_source(captured);
    for (std::size_t end = 0; end < fixture.scenario.source_raw.size(); ++end) {
        const auto prefix = std::span<const u8>(fixture.scenario.source_raw).first(end);
        std::istringstream input(BinaryString(prefix), std::ios::binary);
        check(WorldMigrationSourceCapture::CaptureCheckpointFromStream(input, &captured) == Code::ERR_WORLD_CHECKPOINT_INVALID &&
            old_source.Matches(captured), "WLC每个截断位置均拒绝并保护完整旧来源");
    }
    auto extra_wlc = fixture.scenario.source_raw;
    extra_wlc.push_back(0);
    std::istringstream extra_input(BinaryString(extra_wlc), std::ios::binary);
    check(WorldMigrationSourceCapture::CaptureCheckpointFromStream(extra_input, &captured) == Code::ERR_WORLD_CHECKPOINT_INVALID &&
        old_source.Matches(captured), "WLC额外尾字节拒绝并保护旧来源");

    std::vector<u8> journal = fixture.target_bytes;
    std::vector<std::size_t> boundaries{journal.size()};
    std::vector<WorldCheckpoint> checkpoints{fixture.scenario.target};
    for (unsigned step = 1; step <= 2; ++step) {
        rich::Good(fixture.scenario.owner->AdvanceTime(fixture.scenario.target.time + step), "截断控制正式推进target");
        rich::Good(WorldEventJournal::Save(*fixture.scenario.owner, &journal).error_code, "截断控制正式追加target后缀");
        boundaries.push_back(journal.size());
        checkpoints.push_back(fixture.scenario.owner->ExportCheckpoint());
    }
    WorldMigrationSource full;
    rich::Good(WorldMigrationSourceCapture::CaptureJournal(journal, &full), "三帧日志完整控制");
    rich::Good(WorldMigrationSourceCapture::CaptureJournal(journal, &captured), "截断前非空完整目标");
    const migration_execution_schema2::SavedSource old_target(captured);
    std::size_t accepted = 0, rejected = 0;
    for (std::size_t end = 0; end < journal.size(); ++end) {
        const auto prefix = std::span<const u8>(journal).first(end);
        std::istringstream input(BinaryString(prefix), std::ios::binary);
        const auto code = WorldMigrationSourceCapture::CaptureJournalFromStream(input, &captured);
        if (end < boundaries.front()) {
            check(code == Code::ERR_WORLD_EVENT_LOG_TRUNCATED && old_target.Matches(captured),
                "WLJ首帧完成前每位置截断拒绝并保护非空旧来源");
            ++rejected;
            continue;
        }
        const auto complete = static_cast<std::size_t>(std::upper_bound(boundaries.begin(), boundaries.end(), end) - boundaries.begin());
        const auto prefix_bytes = boundaries[complete - 1];
        const auto& descriptor = *captured.Describe();
        check(code == Code::SUCCESS && *captured.Checkpoint() == checkpoints[complete - 1] &&
            descriptor.journal->complete_frames == complete && descriptor.complete_prefix_bytes == prefix_bytes &&
            descriptor.journal->truncated_tail == (end != prefix_bytes) && descriptor.actual_bytes == end &&
            descriptor.actual_sha256 == SHA256::Hash(prefix),
            "WLJ每个后缀截断位置保留实际原尾摘要并选择正确末完整CP");
        ++accepted;
    }
    check(accepted + rejected == journal.size() && rejected == boundaries.front(),
        "三帧段每个截断位置都有独立分类");
    for (unsigned fault = 0; fault < 3; ++fault) {
        auto corrupt = journal;
        const auto offset = boundaries[0];
        if (fault == 0) corrupt[offset] ^= 1;
        if (fault == 1) corrupt[offset + 24] ^= 1;
        if (fault == 2) corrupt[offset + kWorldCheckpointJournalHeaderBytes] ^= 1;
        const migration_execution_schema2::SavedSource before(captured);
        check(WorldMigrationSourceCapture::CaptureJournal(corrupt, &captured) == Code::ERR_WORLD_EVENT_LOG_INVALID &&
            before.Matches(captured), "完整续帧的错误头、校验和及载荷拒绝，不能降为未完成尾");
    }
    for (unsigned axis = 0; axis < 2; ++axis) {
        const migration_execution_schema2::SavedSource before(captured);
        WorldMigrationSourceReadOptions limits{journal.size(), 3};
        if (axis == 0) --limits.max_total_bytes;
        else --limits.max_frames;
        check(WorldMigrationSourceCapture::CaptureJournal(journal, &captured, nullptr, limits) == Code::ERR_WORLD_EVENT_LOG_INVALID &&
            before.Matches(captured), "完整日志总字节或帧额度少一按捕获器原分类拒绝");
        check(WorldMigrationSourceCapture::CaptureJournal(journal, &captured, nullptr, {journal.size(), 3}) == Code::SUCCESS,
            "日志恰限修正后立即成功捕获");
    }

    WorldColdRecoveredMigration output;
    rich::Good(fixture.Recover(&output), "指定计划截断前非空共同输出");
    const SavedColdPair old_pair(output);
    for (std::size_t end = 0; end < fixture.scenario.plan_bytes.size(); ++end)
        check(WorldMigrationColdRecovery::Prepare(fixture.scenario.source, fixture.target, fixture.link,
            std::span<const u8>(fixture.scenario.plan_bytes).first(end), fixture.source_shape,
            std::cref(fixture.source_installation), fixture.target_shape, std::cref(fixture.target_installation), &output) ==
            Code::ERR_WORLD_MIGRATION_BINDING_MISMATCH && old_pair.Matches(output),
            "指定Plan每位置截断均拒绝且保护完整旧共同输出");
    std::vector<u8> link_bytes;
    rich::Good(WorldMigrationLinkCodec::Encode(fixture.link, &link_bytes), "截断控制实际WLM编码");
    WorldMigrationLink decoded;
    rich::Good(WorldMigrationLinkCodec::Decode(link_bytes, &decoded), "WLM非空解码输出基线");
    const auto old_link = *decoded.Describe();
    const auto old_plan_address = decoded.PlanBytes().data();
    for (std::size_t end = 0; end < link_bytes.size(); ++end)
        check(WorldMigrationLinkCodec::Decode(std::span<const u8>(link_bytes).first(end), &decoded) != Code::SUCCESS &&
            *decoded.Describe() == old_link && decoded.PlanBytes().data() == old_plan_address,
            "WLM每位置截断拒绝且保护完整旧关联和原块寿命");
    link_bytes.push_back(0);
    check(WorldMigrationLinkCodec::Decode(link_bytes, &decoded) == Code::ERR_WORLD_MIGRATION_INVALID &&
        *decoded.Describe() == old_link && decoded.PlanBytes().data() == old_plan_address,
        "WLM额外尾字节拒绝且保持旧关联");
    check(fixture.Recover(&output) == Code::SUCCESS, "修正所有截断输入后完整冷恢复可立即重试");
}

template<class Check>
void FileBindingFailures(Check check) {
    for (bool journal_source : {false, true}) {
        RecoveryFixture fixture(rich::samples[0], journal_source);
        for (unsigned step = 1; step <= 2; ++step) {
            rich::Good(fixture.scenario.owner->AdvanceTime(fixture.scenario.target.time + step), "文件拒绝控制正式推进target");
            rich::Good(WorldEventJournal::Save(*fixture.scenario.owner, &fixture.target_bytes).error_code,
                "文件拒绝控制正式发布target后缀");
        }
        rich::Good(WorldMigrationSourceCapture::CaptureJournal(fixture.target_bytes, &fixture.target), "文件拒绝控制捕获三帧目标");
        const auto directory = std::filesystem::current_path() / ("cold2-binding-files-" +
            std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
        check(std::filesystem::create_directory(directory), "文件拒绝控制创建新的独立目录");
        files::MigrationFileRequest request;
        request.source_kind = fixture.scenario.source.Describe()->kind;
        request.source = directory / "source.raw";
        request.target = directory / "target.wlj";
        request.link = directory / "link.wlm";
        request.plan = directory / "plan.raw";
        std::vector<u8> link_bytes;
        rich::Good(WorldMigrationLinkCodec::Encode(fixture.link, &link_bytes), "文件拒绝控制编码实际完整WLM");
        const std::array paths{request.source, request.target, request.link, request.plan};
        const std::array originals{fixture.source_bytes, fixture.target_bytes, link_bytes, fixture.scenario.plan_bytes};
        for (std::size_t index = 0; index < paths.size(); ++index) WriteClosed(paths[index], originals[index], check);
        files::MigrationRecoveredFiles output;
        auto recover = [&](const files::MigrationFileRequest& selected, const files::MigrationFileReadLimits& limits = {}) {
            return files::MigrationFileHost::Recover(selected, fixture.source_shape, std::cref(fixture.source_installation),
                fixture.target_shape, std::cref(fixture.target_installation), &output, nullptr, limits);
        };
        check(recover(request) == Code::SUCCESS, "真实三帧文件恢复成功控制");
        auto reject_changed_file = [&](std::size_t index, std::span<const u8> changed, Code expected) {
            const SavedFileRecovery before(output);
            WriteClosed(paths[index], changed, check);
            check(recover(request) == expected && before.Matches(output),
                "实际文件损坏或错误绑定按原分类拒绝并保护完整共同输出");
            WriteClosed(paths[index], originals[index], check);
            check(recover(request) == Code::SUCCESS, "修正实际文件后立即重试成功");
        };
        for (std::size_t index = 0; index < paths.size(); ++index) {
            const auto truncated = index == 0 && journal_source ? Code::ERR_WORLD_EVENT_LOG_TRUNCATED :
                index == 1 ? Code::ERR_WORLD_EVENT_LOG_TRUNCATED : index == 3 ? Code::ERR_WORLD_MIGRATION_BINDING_MISMATCH :
                    index == 0 ? Code::ERR_WORLD_CHECKPOINT_INVALID : Code::ERR_WORLD_MIGRATION_INVALID;
            for (const auto end : {std::size_t{0}, std::size_t{1}})
                reject_changed_file(index, std::span<const u8>(originals[index]).first(end), truncated);
            if (index != 1) reject_changed_file(index, std::span<const u8>(originals[index]).first(originals[index].size() - 1), truncated);
            auto changed = originals[index];
            changed.push_back(0);
            if (index != 1) {
                const auto extra = index == 0 && journal_source ? Code::ERR_WORLD_MIGRATION_BINDING_MISMATCH :
                    index == 0 ? Code::ERR_WORLD_CHECKPOINT_INVALID : index == 3 ? Code::ERR_WORLD_MIGRATION_BINDING_MISMATCH :
                        Code::ERR_WORLD_MIGRATION_INVALID;
                reject_changed_file(index, changed, extra);
            }
        }
        auto tail = originals[1];
        tail.insert(tail.end(), originals[1].begin(), originals[1].begin() + 17);
        WriteClosed(request.target, tail, check);
        check(recover(request) == Code::SUCCESS && output.Recovery()->TargetDescriptor()->journal->truncated_tail &&
            output.Recovery()->TargetDescriptor()->actual_bytes == tail.size() &&
            output.Recovery()->TargetDescriptor()->complete_prefix_bytes == originals[1].size() &&
            output.Recovery()->TargetRuntime()->ExportCheckpoint() == *fixture.target.Checkpoint() &&
            output.Recovery()->TargetDescriptor()->actual_sha256 == SHA256::Hash(tail),
            "实际目标文件合法未完成尾保持首帧关联、实际尾摘要及末完整恢复");
        WriteClosed(request.target, originals[1], check);
        check(recover(request) == Code::SUCCESS, "完整目标文件修正后立即恢复");
        files::MigrationFileReadLimits short_frames;
        short_frames.target.max_frames = 2;
        const SavedFileRecovery frame_before(output);
        check(recover(request, short_frames) == Code::ERR_WORLD_EVENT_LOG_INVALID && frame_before.Matches(output),
            "实际文件目标帧额度不足保持捕获器错误及非空共同输出");
        check(recover(request) == Code::SUCCESS, "修正文件帧额度后立即成功");
        auto wrong_kind = request;
        wrong_kind.source_kind = journal_source ? WorldMigrationSourceKind::WLC1_DOCUMENT : WorldMigrationSourceKind::WLJ1_SEGMENT;
        const SavedFileRecovery kind_before(output);
        check(recover(wrong_kind) != Code::SUCCESS && kind_before.Matches(output), "实际文件错误来源种类拒绝且保护旧对");
        check(recover(request) == Code::SUCCESS, "修正来源种类后立即成功");
        auto directory_input = request;
        directory_input.plan = directory;
        const SavedFileRecovery directory_before(output);
        check(recover(directory_input) == Code::ERR_WORLD_MIGRATION_INVALID && directory_before.Matches(output),
            "真实目录作为文件的打开或读错拒绝且保护旧输出");
        check(recover(request) == Code::SUCCESS, "修正目录输入后立即成功");

        WorldColdRecoveredMigration pair;
        rich::Good(fixture.Recover(&pair), "结构合法错关联的非空旧对");
        const SavedColdPair pair_before(pair);
        auto check_mismatch = [&](const WorldMigrationSource& source, const WorldMigrationSource& target,
            const WorldMigrationLink& link, std::span<const u8> plan) {
            check(WorldMigrationColdRecovery::Prepare(source, target, link, plan, fixture.source_shape,
                std::cref(fixture.source_installation), fixture.target_shape, std::cref(fixture.target_installation), &pair) ==
                Code::ERR_WORLD_MIGRATION_BINDING_MISMATCH && pair_before.Matches(pair),
                "结构合法但实际原档、首边界或WLM不匹配时拒绝并保护旧对");
        };
        RecoveryFixture other(rich::samples[0], !journal_source);
        check_mismatch(other.scenario.source, fixture.target, fixture.link, fixture.scenario.plan_bytes);
        check_mismatch(fixture.scenario.source, fixture.target, other.link, other.scenario.plan_bytes);
        WorldMigrationSource wrong_first;
        std::vector<u8> different_first;
        rich::Good(WorldEventJournal::Save(*fixture.scenario.owner, &different_first).error_code, "结构合法异首帧从实际末边界发布");
        rich::Good(WorldMigrationSourceCapture::CaptureJournal(different_first, &wrong_first), "结构合法异首帧捕获成功");
        check_mismatch(fixture.scenario.source, wrong_first, fixture.link, fixture.scenario.plan_bytes);
        if (journal_source) {
            WorldMigrationSource truncated_source;
            rich::Good(WorldMigrationSourceCapture::CaptureJournal(fixture.source_bytes, &truncated_source),
                "WLJ来源逐位置截断前的完整非空控制");
            const migration_execution_schema2::SavedSource source_before(truncated_source);
            for (std::size_t end = 0; end < fixture.source_bytes.size(); ++end) {
                std::istringstream input(BinaryString(std::span<const u8>(fixture.source_bytes).first(end)), std::ios::binary);
                check(WorldMigrationSourceCapture::CaptureJournalFromStream(input, &truncated_source) == Code::ERR_WORLD_EVENT_LOG_TRUNCATED &&
                    source_before.Matches(truncated_source), "实际WLJ来源首帧每位置截断拒绝且保护完整旧来源");
            }
            auto different_tail = fixture.source_bytes;
            different_tail.insert(different_tail.end(), fixture.source_bytes.begin(), fixture.source_bytes.begin() + 17);
            WorldMigrationSource same_cp;
            rich::Good(WorldMigrationSourceCapture::CaptureJournal(different_tail, &same_cp), "来源合法尾完整捕获");
            check(*same_cp.Checkpoint() == fixture.source_cp && same_cp.Describe()->actual_sha256 !=
                fixture.scenario.source.Describe()->actual_sha256, "来源末CP相同但实际尾原字节不同");
            check_mismatch(same_cp, fixture.target, fixture.link, fixture.scenario.plan_bytes);
        }
        check(fixture.Recover(&pair) == Code::SUCCESS, "改回实际绑定两端后立即重试");
    }
}
} // namespace worldloom::tests::migration_cold_recovery
