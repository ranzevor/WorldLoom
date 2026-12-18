#include <worldloom/kernel/world_migration.hpp>
#include "../support/world_migration_fixtures.hpp"
#include "../support/world_migration_schema1_golden.hpp"
#include "../support/world_migration_schema1_invalid.hpp"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <string>
#include <vector>

namespace {
using namespace worldloom::kernel;
namespace fixture = worldloom::tests::migration;
namespace golden = worldloom::tests::world_migration_schema1_golden;
unsigned checks = 0, failures = 0;
void Check(bool value, const char* reason) {
    ++checks;
    if (!value) { ++failures; std::fprintf(stderr, "FAIL check=%u reason=%s\n", checks, reason); }
}
void Require(bool value, const char* reason) { Check(value, reason); if (!value) std::exit(2); }
bool Equal(std::span<const u8> a, std::span<const u8> b) { return std::equal(a.begin(), a.end(), b.begin(), b.end()); }
u64 Get(std::span<const u8> bytes, std::size_t offset, unsigned n) {
    Require(offset <= bytes.size() && n <= bytes.size() - offset, "独立布局读取范围有效");
    u64 value = 0; for (unsigned i = 0; i < n; ++i) value |= static_cast<u64>(bytes[offset + i]) << (8 * i);
    return value;
}
void Set(std::vector<u8>& bytes, std::size_t offset, u64 value, unsigned n) {
    Require(offset <= bytes.size() && n <= bytes.size() - offset, "独立布局写入范围有效");
    for (unsigned i = 0; i < n; ++i) bytes[offset + i] = static_cast<u8>(value >> (8 * i));
}
std::size_t SkipKey(std::span<const u8> bytes, std::size_t offset) {
    offset += 4; offset += 8 + static_cast<std::size_t>(Get(bytes, offset, 8));
    return offset + 8 + static_cast<std::size_t>(Get(bytes, offset, 8));
}
u64 FNV(std::span<const u8> bytes) {
    u64 value = 14695981039346656037ull; for (u8 b : bytes) { value ^= b; value *= 1099511628211ull; } return value;
}
void Checksum(std::vector<u8>& bytes) { Set(bytes, 16, FNV(std::span<const u8>(bytes).subspan(24)), 8); }
void PlanChecksum(std::vector<u8>& bytes, std::size_t begin) {
    const auto digest = SHA256::Hash(std::span<const u8>(bytes).subspan(begin));
    std::copy(digest.bytes.begin(), digest.bytes.end(), bytes.begin() + static_cast<std::ptrdiff_t>(begin - 32));
    Checksum(bytes);
}
void ShapeControls() {
    auto runtime = fixture::Source();
    const auto point = runtime->ExportCheckpoint();
    WorldMigrationSource source, target;
    fixture::Capture(point, &source, true, 2); fixture::Capture(point, &target, true);
    WorldMigrationPlanDocument plan; fixture::Plan(source, point, &plan);
    WorldMigrationLink link;
    Require(WorldMigrationLinkBuilder::Build(source, target, plan, &link) == ErrorCode::SUCCESS, "真实双帧no-op绑定成功");
    std::vector<u8> raw; Require(WorldMigrationLinkCodec::Encode(link, &raw) == ErrorCode::SUCCESS, "真实双帧关联编码成功");
    const auto saved = *link.Describe();
    const auto source_bytes = SkipKey(raw, 24) + 2 + 57;
    const auto first = source_bytes + 120 + 1;
    const auto last = first + 108;
    const auto plan_begin = raw.size() - link.PlanBytes().size();
    const auto plan_source_bytes = SkipKey(raw, SkipKey(raw, plan_begin + 4) + 8 + 1) + 57;
    auto bad = raw;
    Set(bad, source_bytes + 40, Get(raw, source_bytes + 40, 8) + 1, 8);
    Set(bad, source_bytes + 80, Get(raw, source_bytes + 80, 8) + 1, 8);
    Set(bad, last, Get(raw, last, 8) + 1, 8); Set(bad, last + 8, Get(raw, last + 8, 8) + 1, 8);
    Set(bad, plan_source_bytes + 40, Get(raw, plan_source_bytes + 40, 8) + 1, 8);
    Set(bad, plan_source_bytes + 80, Get(raw, plan_source_bytes + 80, 8) + 1, 8); PlanChecksum(bad, plan_begin);
    Check(WorldMigrationLinkCodec::Decode(bad, &link) == ErrorCode::ERR_WORLD_MIGRATION_INVALID,
        "完整双帧之间不可能存在未计帧间隙");
    Check(link.HasValue() && *link.Describe() == saved, "间隙拒绝保留非空旧关联");
    Require(WorldMigrationLinkCodec::Decode(raw, &link) == ErrorCode::SUCCESS, "间隙拒绝后真实字节可重试");
    bad = raw;
    const u64 gap = kWorldCheckpointMaxPayloadBytes + 57;
    Set(bad, first + 20, point.revision - 1, 8);
    Set(bad, source_bytes + 40, Get(raw, source_bytes + 40, 8) + gap, 8);
    Set(bad, source_bytes + 80, Get(raw, source_bytes + 80, 8) + gap, 8);
    Set(bad, last, Get(raw, last, 8) + gap, 8); Set(bad, last + 8, Get(raw, last + 8, 8) + gap, 8);
    Set(bad, first + 216, 3, 8); Set(bad, first + 224, 3, 8);
    Set(bad, plan_source_bytes + 40, Get(raw, plan_source_bytes + 40, 8) + gap, 8);
    Set(bad, plan_source_bytes + 80, Get(raw, plan_source_bytes + 80, 8) + gap, 8); PlanChecksum(bad, plan_begin);
    Check(WorldMigrationLinkCodec::Decode(bad, &link) == ErrorCode::ERR_WORLD_MIGRATION_INVALID,
        "单个中间帧不能超过真实WLC载荷最大宽度");
    Require(WorldMigrationLinkCodec::Decode(raw, &link) == ErrorCode::SUCCESS, "最大宽度拒绝后真实字节可重试");
    bad = raw;
    Set(bad, source_bytes + 40, Get(raw, source_bytes + 40, 8) + 56, 8);
    Set(bad, source_bytes + 80, Get(raw, source_bytes + 80, 8) + 56, 8);
    Set(bad, last, Get(raw, last, 8) + 56, 8); Set(bad, last + 8, Get(raw, last + 8, 8) + 56, 8);
    Set(bad, first + 216, 3, 8); Set(bad, first + 224, 3, 8);
    Set(bad, plan_source_bytes + 40, Get(raw, plan_source_bytes + 40, 8) + 56, 8);
    Set(bad, plan_source_bytes + 80, Get(raw, plan_source_bytes + 80, 8) + 56, 8); PlanChecksum(bad, plan_begin);
    Check(WorldMigrationLinkCodec::Decode(bad, &link) == ErrorCode::ERR_WORLD_MIGRATION_INVALID,
        "同修订所有重复原帧必须具有同一实际宽度");
    Require(WorldMigrationLinkCodec::Decode(raw, &link) == ErrorCode::SUCCESS, "同修订宽度拒绝后真实字节可重试");
    bad = raw;
    const u64 maximum_tail = kWorldCheckpointMaxPayloadBytes + 56;
    Set(bad, source_bytes + 80, Get(raw, source_bytes + 40, 8) + maximum_tail, 8);
    Set(bad, plan_source_bytes + 80, Get(raw, source_bytes + 40, 8) + maximum_tail, 8);
    Set(bad, first + 224, 3, 8); Set(bad, first + 232, 1, 1); PlanChecksum(bad, plan_begin);
    Check(WorldMigrationLinkCodec::Decode(bad, &link) == ErrorCode::ERR_WORLD_MIGRATION_INVALID,
        "合法不完整尾不能容纳一个最大完整帧");
    Require(WorldMigrationLinkCodec::Decode(raw, &link) == ErrorCode::SUCCESS, "非法尾长度拒绝后真实字节可重试");
    bad = raw; bad[first + 76] ^= 1; Checksum(bad);
    Check(WorldMigrationLinkCodec::Decode(bad, &link) == ErrorCode::ERR_WORLD_MIGRATION_INVALID,
        "同修订首末原WLC摘要必须相同");
    Require(WorldMigrationLinkCodec::Decode(raw, &link) == ErrorCode::SUCCESS, "摘要拒绝后真实字节可重试");
    auto semantic = plan;
    auto& changed = semantic.fields.front(); changed.operation = WorldMigrationFieldOperation::CONVERT;
    changed.meaning_after = "同版本新语义"; changed.conversion_policy = WorldMigrationConversionPolicy::REVERSIBLE;
    changed.inverse_converter = fixture::Ref("inverse");
    fixture::Query(semantic, *changed.target, changed.target_value, "field-change");
    std::sort(semantic.queries.begin(), semantic.queries.end(), [](const auto& a, const auto& b) { return a.reference.key.name < b.reference.key.name; });
    Check(WorldMigrationLinkBuilder::Build(source, target, semantic, &link) == ErrorCode::ERR_WORLD_MIGRATION_INVALID,
        "同安装版本不能声明字段含义或单位转换");
    auto options = WorldMigrationCodecOptions{}; options.max_payload_bytes = raw.size() - 24;
    std::vector<u8> exact{1};
    Check(WorldMigrationLinkCodec::Encode(link, &exact, nullptr, options) == ErrorCode::SUCCESS && Equal(exact, raw),
        "仅调整完整link payload精确额度可成功");
}
void Samples() {
    for (const auto& sample : golden::samples) {
        WorldMigrationLink link;
        Require(WorldMigrationLinkCodec::Decode(sample.wlm1, &link) == ErrorCode::SUCCESS, "独立WLM1样本解码成功");
        const auto expected = golden::ExpectedLink(sample.name);
        Check(*link.Describe() == expected && Equal(link.PlanBytes(), sample.plan), "独立布局和内计划精确相等");
        std::vector<u8> bytes{1}; Require(WorldMigrationLinkCodec::Encode(link, &bytes) == ErrorCode::SUCCESS, "独立关联编码成功");
        Check(Equal(bytes, sample.wlm1), "WLM1编码等于独立原字节");
        for (std::size_t n = 0; n < sample.wlm1.size(); ++n) {
            Check(WorldMigrationLinkCodec::Decode(sample.wlm1.first(n), &link) != ErrorCode::SUCCESS, "WLM1逐截断拒绝");
            Check(*link.Describe() == expected && Equal(link.PlanBytes(), sample.plan), "拒绝保护完整旧关联与原计划");
        }
        for (const auto offset : {0u, 8u, 16u}) {
            auto bad = bytes; bad[offset] ^= 1;
            Check(WorldMigrationLinkCodec::Decode(bad, &link) == ErrorCode::ERR_WORLD_MIGRATION_INVALID,
                "独立外头损坏拒绝");
        }
        auto bad = bytes; Set(bad, 4, 2, 4);
        Check(WorldMigrationLinkCodec::Decode(bad, &link) == ErrorCode::ERR_WORLD_MIGRATION_VERSION, "未知WLM1版本拒绝");
        bad = bytes; bad.push_back(0);
        Check(WorldMigrationLinkCodec::Decode(bad, &link) == ErrorCode::ERR_WORLD_MIGRATION_INVALID, "WLM1多余尾拒绝");
    }
}
void IndependentInvalid() {
    namespace invalid = worldloom::tests::world_migration_schema1_invalid;
    WorldMigrationLink link;
    Require(WorldMigrationLinkCodec::Decode(golden::field_conversion_wlm1, &link) == ErrorCode::SUCCESS,
        "独立损坏控制具有完整非空旧关联");
    const auto saved = *link.Describe();
    const auto* pointer = link.Describe(); const auto* raw_pointer = link.PlanBytes().data();
    const std::vector<u8> bytes(link.PlanBytes().begin(), link.PlanBytes().end());
    for (const auto& sample : invalid::samples) {
        const auto result = WorldMigrationLinkCodec::Decode(sample.bytes, &link);
        if (result != sample.expected_error) std::fprintf(stderr, "invalid-sample=%.*s actual=%u expected=%u\n",
            static_cast<int>(sample.name.size()), sample.name.data(), static_cast<unsigned>(result), static_cast<unsigned>(sample.expected_error));
        Check(result == sample.expected_error, "独立重算SHA与FNV后在具体结构阶段拒绝");
        Check(link.Describe() == pointer && link.PlanBytes().data() == raw_pointer && *link.Describe() == saved &&
            Equal(link.PlanBytes(), bytes), "损坏拒绝保留完整旧关联、原字节与借用地址");
        WorldMigrationPlan plan;
        Check(WorldMigrationPlanCodec::Decode(link.PlanBytes(), &plan) == ErrorCode::SUCCESS && *plan.Describe() == saved.plan,
            "损坏拒绝后原借用计划可立即解码");
    }
}
void ActualBindings() {
    for (const bool empty : {false, true}) for (const bool branch : {false, true}) {
        auto runtime = fixture::Source(!empty, branch && !empty, empty);
        const auto point = runtime->ExportCheckpoint();
        WorldCheckpoint changed(point); if (!empty) fixture::ChangedTarget(point, &changed);
        for (const bool journal : {false, true}) {
            WorldMigrationSource source, target;
            fixture::Capture(point, &source, journal, 2, journal); fixture::Capture(changed, &target, true);
            WorldMigrationPlanDocument plan; fixture::Plan(source, changed, &plan);
            WorldMigrationLink link;
            Require(WorldMigrationLinkBuilder::Build(source, target, plan, &link) == ErrorCode::SUCCESS, "实际非空或rev0来源绑定成功");
            const auto saved = *link.Describe(); const std::vector<u8> old_plan(link.PlanBytes().begin(), link.PlanBytes().end());
            Check(WorldMigrationLinkBuilder::CheckBinding(link, source, target) == ErrorCode::SUCCESS, "实际原档再次绑定成功");
            Check(runtime->ExportCheckpoint() == point, "绑定不会采用或修改真实世界");
            WorldMigrationLink parsed; std::vector<u8> bytes;
            Require(WorldMigrationLinkCodec::Encode(link, &bytes) == ErrorCode::SUCCESS &&
                WorldMigrationLinkCodec::Decode(bytes, &parsed) == ErrorCode::SUCCESS, "实际关联持久化编解码成功");
            Check(*parsed.Describe() == saved && Equal(parsed.PlanBytes(), old_plan), "实际所有绑定和原计划完整往返");
            Check(WorldMigrationLinkBuilder::CheckBinding(parsed, source, target) == ErrorCode::SUCCESS, "离线文档重核实际原档成功");
            Check(WorldMigrationLinkBuilder::Build(target, source, plan, &link) != ErrorCode::SUCCESS &&
                *link.Describe() == saved, "来源目标交换拒绝并保留完整输出");
            if (!empty) {
                auto bad_plan = plan; bad_plan.fields.erase(bad_plan.fields.begin());
                Check(WorldMigrationLinkBuilder::Build(source, target, bad_plan, &link) != ErrorCode::SUCCESS, "遗漏字段映射拒绝");
                bad_plan = plan; bad_plan.old_rules.pop_back();
                Check(WorldMigrationLinkBuilder::Build(source, target, bad_plan, &link) == ErrorCode::ERR_WORLD_MIGRATION_BINDING_MISMATCH,
                    "遗漏实际旧规则引用拒绝");
                bad_plan = plan; bad_plan.pending.clear();
                Check(WorldMigrationLinkBuilder::Build(source, target, bad_plan, &link) == ErrorCode::ERR_WORLD_MIGRATION_BINDING_MISMATCH,
                    "遗漏实际active拒绝");
                bad_plan = plan; ++bad_plan.pending.front().action.address.branch_id;
                Check(WorldMigrationLinkBuilder::Build(source, target, bad_plan, &link) == ErrorCode::ERR_WORLD_MIGRATION_BINDING_MISMATCH,
                    "活动发行地址不能用当前分支替代");
            }
            WorldMigrationSource other_source; fixture::Capture(point, &other_source, true, 3, journal);
            Check(WorldMigrationLinkBuilder::CheckBinding(parsed, other_source, target) == ErrorCode::ERR_WORLD_MIGRATION_BINDING_MISMATCH,
                "相同Checkpoint不同原日志前缀拒绝");
            Check(*link.Describe() == saved && Equal(link.PlanBytes(), old_plan), "所有失败保护完整非空关联");
        }
        Require(runtime->AdvanceTime(point.time + 1) == ErrorCode::SUCCESS, "正式时间推进产生合法后续来源");
        const auto later = runtime->ExportCheckpoint();
        Require(WorldRuntime::CheckCheckpointHistory(point, later) == ErrorCode::SUCCESS, "普通历史接受真实续演化");
        WorldMigrationSource source, later_target; fixture::Capture(point, &source); fixture::Capture(later, &later_target, true);
        WorldMigrationPlanDocument plan; fixture::Plan(source, point, &plan);
        WorldMigrationLink link;
        Check(WorldMigrationLinkBuilder::Build(source, later_target, plan, &link) == ErrorCode::ERR_WORLD_MIGRATION_BINDING_MISMATCH,
            "严格配对拒绝普通合法续历史");
    }
}
void TargetFirstAndTail() {
    auto runtime = fixture::Source();
    const auto first = runtime->ExportCheckpoint();
    WorldMigrationSource source, target;
    fixture::Capture(first, &source, true);
    fixture::Capture(first, &target, true);
    WorldMigrationPlanDocument plan; fixture::Plan(source, first, &plan);
    WorldMigrationLink link;
    Require(WorldMigrationLinkBuilder::Build(source, target, plan, &link) == ErrorCode::SUCCESS,
        "目标first控制实际绑定成功");
    const auto saved = *link.Describe();
    Require(runtime->AdvanceTime(first.time + 1) == ErrorCode::SUCCESS, "真实目标后缀采用新时间");
    const auto latest = runtime->ExportCheckpoint();
    std::vector<u8> first_bytes, latest_bytes, journal;
    Require(WorldCheckpointCodec::Encode(first, &first_bytes) == ErrorCode::SUCCESS &&
        WorldCheckpointCodec::Encode(latest, &latest_bytes) == ErrorCode::SUCCESS, "目标首末不同原WLC实际编码");
    Require(WorldEventJournal::Append(first.revision, first_bytes, &journal) == ErrorCode::SUCCESS &&
        WorldEventJournal::Append(latest.revision, latest_bytes, &journal) == ErrorCode::SUCCESS, "目标合法后缀完整追加");
    WorldMigrationSource suffix;
    Require(WorldMigrationSourceCapture::CaptureJournal(journal, &suffix) == ErrorCode::SUCCESS &&
        suffix.Checkpoint()->revision > first.revision, "实际捕获latest不同于first");
    Check(WorldMigrationLinkBuilder::CheckBinding(link, source, suffix) == ErrorCode::SUCCESS,
        "目标合法后续演化仍绑定相同首帧");
    Check(WorldMigrationLinkBuilder::Build(source, suffix, plan, &link) == ErrorCode::SUCCESS && *link.Describe() == saved,
        "Build不会误取目标末边界");
    WorldMigrationSource tail_a, tail_b;
    journal.push_back('W');
    Require(WorldMigrationSourceCapture::CaptureJournal(journal, &tail_a) == ErrorCode::SUCCESS, "实际来源截断尾A合法");
    journal.push_back('L');
    Require(WorldMigrationSourceCapture::CaptureJournal(journal, &tail_b) == ErrorCode::SUCCESS, "实际来源截断尾B合法");
    Check(*tail_a.Checkpoint() == *tail_b.Checkpoint() && tail_a.Describe()->complete_prefix_sha256 ==
        tail_b.Describe()->complete_prefix_sha256 && tail_a.Describe()->actual_sha256 != tail_b.Describe()->actual_sha256,
        "同完整前缀不同实际尾具有各自原摘要");
    WorldMigrationSource later_target; fixture::Capture(latest, &later_target, true);
    fixture::Plan(tail_a, latest, &plan);
    Require(WorldMigrationLinkBuilder::Build(tail_a, later_target, plan, &link) == ErrorCode::SUCCESS,
        "真实合法截断尾来源可关联");
    Check(WorldMigrationLinkBuilder::CheckBinding(link, tail_b, later_target) == ErrorCode::ERR_WORLD_MIGRATION_BINDING_MISMATCH,
        "相同状态和完整前缀不能替代不同原尾来源");
    WorldMigrationSource scalar;
    WorldRuntime scalar_runtime({997, 1}, 7, -17, 2, 3);
    fixture::Capture(scalar_runtime.ExportCheckpoint(), &scalar);
    const auto& scalar_descriptor = *scalar.Describe();
    plan.source_context = {scalar_descriptor.schema_version, scalar_descriptor.profile, scalar_descriptor.address,
        scalar_descriptor.time_domain, scalar_descriptor.definition_version, scalar_descriptor.time_domain_version,
        scalar_descriptor.revision, scalar_descriptor.time};
    plan.source_bytes = {scalar_descriptor.checkpoint_bytes, scalar_descriptor.complete_prefix_bytes, scalar_descriptor.actual_bytes,
        scalar_descriptor.checkpoint_sha256, scalar_descriptor.complete_prefix_sha256, scalar_descriptor.actual_sha256};
    Check(WorldMigrationLinkBuilder::Build(scalar, later_target, plan, &link) == ErrorCode::ERR_WORLD_MIGRATION_INVALID,
        "schema1同REL策略拒绝SCALAR并保留后续跨profile需求");
}
} // namespace

int main(int argc, char** argv) {
    const std::string_view filter = argc > 1 ? argv[1] : "all";
    if (filter != "all" && filter != "source-shape" && filter != "samples" && filter != "actual" && filter != "target-first" && filter != "invalid") return 2;
    if (filter == "all" || filter == "source-shape") ShapeControls();
    if (filter == "all" || filter == "samples") Samples();
    if (filter == "all" || filter == "invalid") IndependentInvalid();
    if (filter == "all" || filter == "actual") ActualBindings();
    if (filter == "all" || filter == "target-first") TargetFirstAndTail();
    std::printf("migration-link checks=%u failures=%u\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
