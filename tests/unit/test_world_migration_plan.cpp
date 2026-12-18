#include <worldloom/kernel/world_migration.hpp>
#include "../support/world_migration_schema1_golden.hpp"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <limits>
#include <source_location>
#include <string>
#include <vector>

namespace {
using namespace worldloom::kernel;
namespace golden = worldloom::tests::world_migration_schema1_golden;
unsigned checks = 0, failures = 0;
void Check(bool value, const char* reason) {
    ++checks;
    if (!value) { ++failures; std::fprintf(stderr, "FAIL check=%u reason=%s\n", checks, reason); }
}
void Require(bool value, const char* reason) { Check(value, reason); if (!value) std::exit(2); }
bool Equal(std::span<const u8> a, std::span<const u8> b) { return std::equal(a.begin(), a.end(), b.begin(), b.end()); }
void Invalid(const WorldMigrationPlanDocument& valid, const std::function<void(WorldMigrationPlanDocument&)>& mutate,
    ErrorCode expected = ErrorCode::ERR_WORLD_MIGRATION_INVALID,
    const std::source_location location = std::source_location::current()) {
    WorldMigrationPlanDocument bad(valid); mutate(bad);
    std::vector<u8> old{1, 2, 3, 4}; const auto saved = old;
    const auto result = WorldMigrationPlanCodec::CheckDocument(bad);
    if (result != expected) std::fprintf(stderr, "mutation-line=%u actual-code=%u expected-code=%u\n",
        location.line(), static_cast<unsigned>(result), static_cast<unsigned>(expected));
    Check(result == expected, "结构化计划拒绝不一致输入");
    Check(WorldMigrationPlanCodec::Encode(bad, &old) == expected && old == saved, "结构拒绝保留完整旧字节");
    Check(valid == golden::ExpectedPlan("field_conversion"), "结构拒绝保护完整来源");
}
void Samples() {
    for (const auto& sample : golden::samples) {
        const auto expected = golden::ExpectedPlan(sample.name);
        Require(WorldMigrationPlanCodec::CheckDocument(expected) == ErrorCode::SUCCESS, "独立计划结构有效");
        WorldMigrationPlan decoded;
        Require(WorldMigrationPlanCodec::Decode(sample.plan, &decoded) == ErrorCode::SUCCESS, "独立计划字节解码成功");
        Check(*decoded.Describe() == expected, "全部独立计划字段精确相等");
        std::vector<u8> encoded{9};
        Require(WorldMigrationPlanCodec::Encode(expected, &encoded) == ErrorCode::SUCCESS, "独立计划期望编码成功");
        Check(Equal(encoded, sample.plan), "编码字节与独立固定样本一致");
        const auto saved = *decoded.Describe();
        for (std::size_t length = 0; length < sample.plan.size(); ++length) {
            Check(WorldMigrationPlanCodec::Decode(sample.plan.first(length), &decoded) != ErrorCode::SUCCESS,
                "每个真实截断位置拒绝");
            Check(decoded.HasValue() && *decoded.Describe() == saved, "截断保护完整非空旧计划");
        }
        encoded.push_back(0);
        Check(WorldMigrationPlanCodec::Decode(encoded, &decoded) == ErrorCode::ERR_WORLD_MIGRATION_INVALID &&
            *decoded.Describe() == saved, "多余尾部拒绝且保留旧计划");
        auto options = WorldMigrationCodecOptions{};
        options.max_payload_bytes = sample.plan.size();
        Check(WorldMigrationPlanCodec::Encode(expected, &encoded, nullptr, options) == ErrorCode::SUCCESS && Equal(encoded, sample.plan),
            "仅调整payload精确额度即可成功");
        Check(WorldMigrationPlanCodec::Decode(sample.plan, &decoded, nullptr, options) == ErrorCode::SUCCESS,
            "精确payload额度允许独立解码");
        options.max_payload_bytes = sample.plan.size() - 1;
        const auto bytes_saved = encoded;
        Check(WorldMigrationPlanCodec::Encode(expected, &encoded, nullptr, options) == ErrorCode::ERR_WORLD_MIGRATION_CAPACITY_EXCEEDED &&
            encoded == bytes_saved, "少一字节额度拒绝且保护字节输出");
        options = {}; options.max_total_entries = 1;
        if (expected.fields.size() > 1) Check(WorldMigrationPlanCodec::CheckDocument(expected, nullptr, options) ==
            ErrorCode::ERR_WORLD_MIGRATION_CAPACITY_EXCEEDED, "聚合条目额度先拒绝");
    }
}
void Structures() {
    const auto p = golden::ExpectedPlan("field_conversion");
    Invalid(p, [](auto& x) { x.key.naming_version = 2; }, ErrorCode::ERR_WORLD_MIGRATION_VERSION);
    Invalid(p, [](auto& x) { x.schema_version = 2; }, ErrorCode::ERR_WORLD_MIGRATION_VERSION);
    Invalid(p, [](auto& x) { x.strategy = static_cast<WorldMigrationStrategy>(2); }, ErrorCode::ERR_WORLD_MIGRATION_VERSION);
    Invalid(p, [](auto& x) { x.version = 0; });
    for (const std::string& name : std::vector<std::string>{"", ".", "..", "-a", "a/b", "a\\b", "a:b", "a b", std::string("a\0b", 3), std::string(129, 'a')})
        Invalid(p, [&name](auto& x) { x.key.name = name; });
    Invalid(p, [](auto& x) { x.source_key = x.target_key; });
    Invalid(p, [](auto& x) { --x.target_context.definition_version; --x.target_context.definition_version; });
    Invalid(p, [](auto& x) { ++x.target_context.revision; });
    Invalid(p, [](auto& x) { ++x.target_context.time; });
    Invalid(p, [](auto& x) { ++x.target_context.address.branch_id; });
    Invalid(p, [](auto& x) { x.source_bytes.actual_bytes = std::numeric_limits<u64>::max(); });
    Invalid(p, [](auto& x) { x.entities.push_back(x.entities.front()); });
    Invalid(p, [](auto& x) { ++x.entities.front().target.value; });
    Invalid(p, [](auto& x) { std::swap(x.fields[0], x.fields[1]); });
    Invalid(p, [](auto& x) { x.fields.front().source->field_id = x.fields[1].source->field_id; });
    Invalid(p, [](auto& x) { x.fields[1].target = x.fields.front().target; });
    Invalid(p, [](auto& x) { x.fields.front().source_value.reset(); });
    Invalid(p, [](auto& x) { x.fields.front().target_value = PropertyValue(false); });
    Invalid(p, [](auto& x) { x.fields[2].meaning_after += "改变"; });
    Invalid(p, [](auto& x) { x.fields.front().conversion_policy = WorldMigrationConversionPolicy::NONE; });
    Invalid(p, [](auto& x) { x.fields.front().inverse_converter.reset(); });
    Invalid(p, [](auto& x) { x.fields.front().meaning_before = std::string("bad\0utf", 7); });
    Invalid(p, [](auto& x) { x.fields.front().meaning_before = std::string("\xc0\xaf", 2); });
    Invalid(p, [](auto& x) { x.fields[1].target_value = PropertyValue(std::numeric_limits<f64>::infinity()); });
    Invalid(p, [](auto& x) { x.losses.clear(); });
    Invalid(p, [](auto& x) { x.losses.front().source_value = PropertyValue("错误值"); });
    Invalid(p, [](auto& x) { x.losses.push_back(x.losses.front()); });
    Invalid(p, [](auto& x) { x.losses.front().kind = WorldMigrationLossKind::CURRENT_FIELD_REMOVED; });
    Invalid(p, [](auto& x) { x.old_rules.push_back(x.old_rules.front()); });
    Invalid(p, [](auto& x) { x.old_rules.front().source.version = 0; });
    Invalid(p, [](auto& x) { x.queries.clear(); });
    Invalid(p, [](auto& x) { x.queries.back().reference.key = x.queries.front().reference.key; ++x.queries.back().reference.version; });
    Invalid(p, [](auto& x) { x.recovery = x.converter; x.recovery.spec_sha256.bytes[0] ^= 1; });
    Invalid(p, [](auto& x) { x.manual_items.emplace_back(); });
    WorldMigrationPlan output;
    auto options = WorldMigrationCodecOptions{}; options.max_total_entries = 0;
    Check(WorldMigrationPlanCodec::Decode(golden::field_conversion_plan, &output, nullptr, options) ==
        ErrorCode::ERR_WORLD_MIGRATION_CAPACITY_EXCEEDED && !output.HasValue(), "非法预算拒绝且输出absent");
    Check(WorldMigrationPlanCodec::Decode({}, nullptr) == ErrorCode::ERR_WORLD_MIGRATION_INVALID, "空输出拒绝");
}
} // namespace

int main(int argc, char** argv) {
    const std::string_view filter = argc > 1 ? argv[1] : "all";
    if (filter != "all" && filter != "samples" && filter != "structures") return 2;
    if (filter == "all" || filter == "samples") Samples();
    if (filter == "all" || filter == "structures") Structures();
    std::printf("migration-plan checks=%u failures=%u\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
