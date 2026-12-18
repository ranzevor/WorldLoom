#include <worldloom/kernel/world_migration_decision.hpp>
#include "../../support/independent_sha256.hpp"
#include "../../support/world_migration_decision_schema2_golden.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <span>
#include <string_view>
#include <type_traits>
#include <variant>
#include <vector>

namespace {
using namespace worldloom::kernel;
using Code = ErrorCode;
namespace fixed = worldloom::tests::world_migration_decision_schema2_golden;
std::size_t checks = 0;
std::string_view sample_name = "schema1";

static_assert(kWorldMigrationDecisionSchemaVersion == 1);
static_assert(kWorldMigrationDeclarationDecisionSchemaVersion == 2);
static_assert(std::is_aggregate_v<WorldMigrationDecisionDocument>);
static_assert(std::variant_size_v<WorldMigrationDecisionCondition> == 3);
static_assert(std::is_same_v<std::variant_alternative_t<0, WorldMigrationDecisionCondition>, WorldMigrationDecisionSourceField>);
static_assert(std::is_same_v<std::variant_alternative_t<1, WorldMigrationDecisionCondition>, WorldMigrationDecisionPreservedBoundary>);
static_assert(std::is_same_v<std::variant_alternative_t<2, WorldMigrationDecisionCondition>, WorldMigrationDecisionDeclarationPreservedBoundary>);
static_assert(!std::is_copy_constructible_v<WorldMigrationDecision>);

void Require(bool ok, const char* reason) {
    ++checks;
    if (!ok) {
        std::fprintf(stderr, "FAIL consumer=world_migration_decision sample=%.*s check=%zu reason=%s\n",
            static_cast<int>(sample_name.size()), sample_name.data(), checks, reason);
        std::exit(1);
    }
}
bool Equal(std::span<const u8> first, std::span<const u8> second) {
    return first.size() == second.size() && std::equal(first.begin(), first.end(), second.begin());
}
u8 Digit(char value) {
    return static_cast<u8>(value <= '9' ? value - '0' : value - 'a' + 10);
}
std::vector<u8> Hex(std::string_view text) {
    std::vector<u8> bytes;
    bytes.reserve(text.size() / 2);
    for (std::size_t offset = 0; offset < text.size(); offset += 2)
        bytes.push_back(static_cast<u8>(Digit(text[offset]) * 16 + Digit(text[offset + 1])));
    return bytes;
}
void Legacy() {
    const auto raw = Hex(
        "574d443101000000ef010000000000003449871f61c1a2ea01000000010000001100000000000000"
        "6d6967726174696f6e2d666978747572650f000000000000006465636973696f6e2d676f6c64656e01"
        "000000000000000100000011000000000000006d6967726174696f6e2d666978747572650b00000000"
        "000000706c616e2d676f6c64656e0200000000000000000102030405060708090a0b0c0d0e0f101112"
        "131415161718191a1b1c1d1e1f0300000002e303000000000000010000000000000007000000020000"
        "000000000003000000000000000500000000000000efffffffffffffff0300000002e30300000000"
        "0000010000000000000007000000030000000000000003000000000000000500000000000000efff"
        "ffffffffffff0100000011000000000000006d6967726174696f6e2d666978747572650c0000000000"
        "00006d65616e696e672d6974656d02e303000000000000010000000000000001000000000000000000"
        "0000010c00000000000000e5ad97e6aeb5e590abe4b9890100000011000000000000006d6967726174"
        "696f6e2d666978747572650b00000000000000617574686f722d726f6c650001030000000000000001"
        "e303000000000000010000000000000001000000000000000000000001010101e30300000000000001"
        "000000000000000100000000000000010000000102e80300000000000002");
    Require(raw.size() == 519 && SHA256::Hash(raw) == worldloom::tests::IndependentSHA256(raw),
        "旧schema1固定519字节且摘要与独立运行时实现一致");
    WorldMigrationDecision decision;
    Require(WorldMigrationDecisionCodec::Decode(raw, &decision) == Code::SUCCESS && decision.HasValue(),
        "单头消费者解析完整旧决定");
    const auto& old = *decision.Describe();
    // 旧聚合的十一个实参保持原顺序；追加成员采用默认版本1。
    const WorldMigrationDecisionDocument copied{old.schema_version, old.key, old.version, old.plan_key,
        old.plan_version, old.plan_scope_sha256, old.source_context, old.target_context, old.item,
        old.outcome, old.conditions};
    Require(copied == old && copied.plan_schema_version == 1 && copied.scope_policy_version == 1,
        "原聚合初始化及新增默认尾版本兼容");
    std::vector<u8> encoded{1, 2, 3};
    Require(WorldMigrationDecisionCodec::CheckDocument(copied) == Code::SUCCESS &&
        WorldMigrationDecisionCodec::Encode(copied, &encoded) == Code::SUCCESS && Equal(encoded, raw),
        "单头消费者旧决定规范字节往返保持");
}

void Schema2(std::size_t index) {
    const auto& sample = fixed::samples[index];
    sample_name = sample.name;
    WorldMigrationPlan plan;
    WorldMigrationDecision decision;
    WorldMigrationSource source, target;
    Require(WorldMigrationPlanCodec::Decode(sample.plan, &plan) == Code::SUCCESS && plan.HasValue() &&
        WorldMigrationDecisionCodec::Decode(sample.decision, &decision) == Code::SUCCESS && decision.HasValue(),
        "kernel目标单头路径加载完整Plan2及WMD2");
    Require(WorldMigrationSourceCapture::CaptureCheckpoint(sample.source, &source) == Code::SUCCESS && source.HasValue() &&
        WorldMigrationSourceCapture::CaptureCheckpoint(sample.target, &target) == Code::SUCCESS && target.HasValue(),
        "单头公开依赖捕获实际来源及目标首WLC");
    const auto saved_plan = *plan.Describe();
    const auto saved_decision = *decision.Describe();
    const auto saved_source = *source.Checkpoint(), saved_target = *target.Checkpoint();
    Require(!saved_source.entities.empty() && !saved_source.actions.empty() && !saved_source.active_actions.empty() &&
        !saved_source.receipts.empty() && !saved_source.events.empty() && saved_plan.manual_items.size() == 1,
        "真实非空状态包含历史活动预约缓存事件及人工项目");
    Require(saved_decision.schema_version == kWorldMigrationDeclarationDecisionSchemaVersion &&
        saved_decision.plan_schema_version == kWorldMigrationDeclarationPlanSchemaVersion && saved_decision.scope_policy_version == 2,
        "WMD2显式使用公开决定计划及范围版本");
    const WorldMigrationDecisionCondition declaration = WorldMigrationDecisionDeclarationPreservedBoundary{};
    Require(declaration.index() == 2 && std::holds_alternative<WorldMigrationDecisionDeclarationPreservedBoundary>(declaration),
        "公开新条件完整名称及第三variant序号");
    std::size_t fields = 0, full_boundaries = 0, declaration_boundaries = 0;
    for (const auto& condition : saved_decision.conditions) std::visit([&](const auto& value) {
        using T = std::decay_t<decltype(value)>;
        if constexpr (std::is_same_v<T, WorldMigrationDecisionSourceField>) ++fields;
        else if constexpr (std::is_same_v<T, WorldMigrationDecisionPreservedBoundary>) ++full_boundaries;
        else if constexpr (std::is_same_v<T, WorldMigrationDecisionDeclarationPreservedBoundary>) ++declaration_boundaries;
    }, condition);
    Require(fields == 1 && declaration_boundaries == 1 && full_boundaries == index,
        "消费者visitor覆盖原kind1 kind2及新kind3");
    Require(WorldMigrationDecisionCodec::CheckDocument(saved_decision) == Code::SUCCESS, "WMD2完整文档公开校验");
    std::vector<u8> encoded{9, 8, 7};
    Require(WorldMigrationDecisionCodec::Encode(saved_decision, &encoded) == Code::SUCCESS && Equal(encoded, sample.decision),
        "WMD2规范编码等于固定独立原件");
    auto scope = SHA256::Hash("previous independent consumer scope");
    Require(WorldMigrationDecisionCodec::ComputePlanScope(saved_plan, &scope) == Code::SUCCESS && scope == SHA256::Hash(sample.scope),
        "scope2公开入口等于完整独立投影SHA");
    const auto& item = saved_plan.manual_items.front();
    Require(WorldMigrationDecisionCodec::CheckApplicability(saved_decision, saved_plan, item, saved_source, saved_target) == Code::SUCCESS &&
        WorldMigrationDecisionCodec::CheckBinding(sample.decision, saved_plan, item, saved_source, saved_target) == Code::SUCCESS,
        "实际非空两端及原WMD2字节批准绑定");
    WorldMigrationPlan kind2_plan;
    WorldMigrationDecision kind2;
    const auto kind2_bytes = index == 0 ? std::span<const u8>(fixed::kSample0_kind2_wmd) : std::span<const u8>(fixed::kSample1_kind2_wmd);
    const auto kind2_plan_bytes = index == 0 ? std::span<const u8>(fixed::kSample0_kind2_plan) : std::span<const u8>(fixed::kSample1_kind2_plan);
    Require(WorldMigrationPlanCodec::Decode(kind2_plan_bytes, &kind2_plan) == Code::SUCCESS &&
        WorldMigrationDecisionCodec::Decode(kind2_bytes, &kind2) == Code::SUCCESS && kind2_plan.HasValue() && kind2.HasValue(),
        "kind2消费者使用同名计划及决定变体");
    const auto expected = index == 0 ? Code::ERR_WORLD_MIGRATION_BINDING_MISMATCH : Code::SUCCESS;
    Require(WorldMigrationDecisionCodec::CheckBinding(kind2_bytes, *kind2_plan.Describe(), kind2_plan.Describe()->manual_items.front(),
        saved_source, saved_target) == expected, "kind2完整Options相等政策保持");
    const auto* pointer = decision.Describe();
    Require(WorldMigrationDecisionCodec::Decode({}, &decision) == Code::ERR_WORLD_MIGRATION_INVALID &&
        decision.HasValue() && decision.Describe() == pointer && *decision.Describe() == saved_decision,
        "非法输入保护完整非空旧决定及Describe借用");
    Require(WorldMigrationDecisionCodec::Decode(sample.decision, &decision) == Code::SUCCESS &&
        *decision.Describe() == saved_decision, "同旧输出立即合法重试");
    Require(*plan.Describe() == saved_plan && *source.Checkpoint() == saved_source && *target.Checkpoint() == saved_target,
        "公开消费者检查保持完整计划及真实两端");
}
}

int main() {
    WorldMigrationDecision empty;
    Require(WorldMigrationDecisionCodec::Decode({}, &empty) == Code::ERR_WORLD_MIGRATION_INVALID &&
        !empty.HasValue() && !empty.Describe(), "旧空决定消费者拒绝边界保持");
    Legacy();
    Schema2(0); Schema2(1);
    std::printf("status=passed consumer=world_migration_decision checks=%zu\n", checks);
    return 0;
}
