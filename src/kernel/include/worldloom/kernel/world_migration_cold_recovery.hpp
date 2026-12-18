#pragma once

#include <worldloom/kernel/world_migration.hpp>
#include <worldloom/kernel/world_runtime.hpp>

#include <algorithm>
#include <functional>
#include <memory>
#include <new>
#include <optional>
#include <span>
#include <string>
#include <variant>
#include <vector>

namespace worldloom::kernel {

// 宿主选择的完整安装形状；目录额度为空表示普通未启用目录的工厂。
struct WorldMigrationRuntimeShape {
    ~WorldMigrationRuntimeShape() = default;
    WorldAddress address{};
    WorldRuntimeProfile profile = WorldRuntimeProfile::RELATIONS;
    TimeDomainId time_domain = 0;
    DefinitionVersion definition_version = 0;
    TimeDomainVersion time_domain_version = 0;
    std::optional<RelationOptions> relations;
    WorldRuntimeDispatchPolicy dispatch;
    std::optional<WorldRuntimeCatalogLimits> catalog_limits;
    [[nodiscard]] bool operator==(const WorldMigrationRuntimeShape&) const = default;
};

// 仅同步借用；variant中的实际类型决定工厂，不复制规则或授予采用权限。
using WorldMigrationInstallationView = std::variant<
    std::reference_wrapper<const WorldRuntimeInstallation>,
    std::reference_wrapper<const WorldRuntimeCatalogInstallation>>;

class WorldMigrationColdRecovery;

// 描述固定交付边界；运行实例后续只通过正式WorldRuntime入口推进。
class WorldColdRecoveredMigration {
    struct Payload {
        std::unique_ptr<WorldRuntime> source, target;
        WorldMigrationSourceDescriptor source_descriptor, target_descriptor;
        WorldMigrationRuntimeShape source_shape, target_shape;
        WorldMigrationLinkDocument link;
        std::vector<u8> plan_bytes = std::vector<u8>(0);
    };
public:
    WorldColdRecoveredMigration() noexcept = default;
    ~WorldColdRecoveredMigration() = default;
    WorldColdRecoveredMigration(const WorldColdRecoveredMigration&) = delete;
    WorldColdRecoveredMigration& operator=(const WorldColdRecoveredMigration&) = delete;

    [[nodiscard]] bool HasValue() const noexcept { return payload_ != nullptr; }
    void Swap(WorldColdRecoveredMigration& other) noexcept { payload_.swap(other.payload_); }
    [[nodiscard]] WorldRuntime* SourceRuntime() noexcept { return payload_ ? payload_->source.get() : nullptr; }
    [[nodiscard]] const WorldRuntime* SourceRuntime() const noexcept { return payload_ ? payload_->source.get() : nullptr; }
    [[nodiscard]] WorldRuntime* TargetRuntime() noexcept { return payload_ ? payload_->target.get() : nullptr; }
    [[nodiscard]] const WorldRuntime* TargetRuntime() const noexcept { return payload_ ? payload_->target.get() : nullptr; }
    [[nodiscard]] const WorldMigrationSourceDescriptor* SourceDescriptor() const noexcept {
        return payload_ ? &payload_->source_descriptor : nullptr;
    }
    [[nodiscard]] const WorldMigrationSourceDescriptor* TargetDescriptor() const noexcept {
        return payload_ ? &payload_->target_descriptor : nullptr;
    }
    [[nodiscard]] const WorldMigrationRuntimeShape* SourceShape() const noexcept {
        return payload_ ? &payload_->source_shape : nullptr;
    }
    [[nodiscard]] const WorldMigrationRuntimeShape* TargetShape() const noexcept {
        return payload_ ? &payload_->target_shape : nullptr;
    }
    [[nodiscard]] const WorldMigrationLinkDocument* Link() const noexcept {
        return payload_ ? &payload_->link : nullptr;
    }
    [[nodiscard]] std::span<const u8> PlanBytes() const noexcept {
        return payload_ ? std::span<const u8>(payload_->plan_bytes) : std::span<const u8>{};
    }
private:
    std::unique_ptr<Payload> payload_;
    friend class WorldMigrationColdRecovery;
};

class WorldMigrationColdRecovery {
    using Code = ErrorCode;
public:
    // 单所有者同步借用；输入、旧输出及诊断存储须相互满足接口的独立寿命。
    // 先核两侧形状，再恢复source/target，全部报告完成后一次Swap；失败保持旧对。
    // 费用为正式关联重建、两工厂、完整CP比较和描述复制；不执行文件I/O。
    [[nodiscard]] static ErrorCode Prepare(
        const WorldMigrationSource& source, const WorldMigrationSource& target_segment,
        const WorldMigrationLink& link, std::span<const u8> specified_plan_bytes,
        const WorldMigrationRuntimeShape& source_shape, const WorldMigrationInstallationView& source_installation,
        const WorldMigrationRuntimeShape& target_shape, const WorldMigrationInstallationView& target_installation,
        WorldColdRecoveredMigration* output, std::string* error_message = nullptr,
        const WorldMigrationCodecOptions& options = {}
    ) {
        try {
            if (!output || !source.HasValue() || !target_segment.HasValue() || !link.HasValue())
                return Fail(Code::ERR_WORLD_MIGRATION_INVALID, "冷恢复来源、关联或共同输出为空", error_message);
            const auto& plan = link.Describe()->plan;
            const auto& source_cp = *source.Checkpoint();
            const auto& target_cp = *target_segment.Checkpoint();
            const bool declaration = plan.schema_version == kWorldMigrationDeclarationPlanSchemaVersion &&
                plan.strategy == WorldMigrationStrategy::REL_DECLARATION_EVOLUTION && plan.declaration_evolution;
            const bool profile = plan.schema_version == kWorldMigrationExtendedPlanSchemaVersion &&
                migration_detail::IsExtendedStrategy(plan.strategy) && plan.profile_evolution;
            if ((!declaration && !profile) ||
                source_cp.schema_version != plan.source_context.schema_version ||
                source_cp.profile != plan.source_context.profile ||
                target_cp.schema_version != plan.target_context.schema_version ||
                target_cp.profile != plan.target_context.profile ||
                (declaration && (source_cp.profile != WorldRuntimeProfile::RELATIONS ||
                    target_cp.profile != WorldRuntimeProfile::RELATIONS)))
                return Fail(Code::ERR_WORLD_MIGRATION_VERSION, "成对冷恢复需要受支持的迁移计划与对应检查点", error_message);
            if (specified_plan_bytes.size() != link.PlanBytes().size() ||
                !std::equal(specified_plan_bytes.begin(), specified_plan_bytes.end(), link.PlanBytes().begin()))
                return Fail(Code::ERR_WORLD_MIGRATION_BINDING_MISMATCH, "指定计划原块与迁移关联不同", error_message);
            const auto binding = WorldMigrationLinkBuilder::CheckBinding(link, source, target_segment, error_message, options);
            if (binding != Code::SUCCESS) return binding;
            const WorldRuntimeDispatchPolicy source_dispatch = declaration ?
                plan.declaration_evolution->source_dispatch : plan.profile_evolution->source_dispatch;
            const WorldRuntimeDispatchPolicy target_dispatch = declaration ?
                plan.declaration_evolution->target_dispatch : plan.profile_evolution->target_dispatch;
            const std::optional<RelationOptions> source_options = declaration ?
                std::optional<RelationOptions>(plan.declaration_evolution->source_options) :
                plan.profile_evolution->source_options;
            const std::optional<RelationOptions> target_options = declaration ?
                std::optional<RelationOptions>(plan.declaration_evolution->target_options) :
                plan.profile_evolution->target_options;
            const auto& target_defaults = declaration ?
                plan.declaration_evolution->target_defaults : plan.profile_evolution->target_defaults;
            if (!MatchesCheckpoint(source_shape, source_cp) || !MatchesCheckpoint(target_shape, target_cp) ||
                source_shape.dispatch != source_dispatch || target_shape.dispatch != target_dispatch ||
                source_shape.relations != source_options || target_shape.relations != target_options ||
                !MatchesInstallation(source_shape, source_installation) || !MatchesInstallation(target_shape, target_installation) ||
                !MatchesTargetDefaults(target_installation, target_defaults))
                return Fail(Code::ERR_WORLD_CHECKPOINT_VERSION, "冷恢复形状与完整声明或实际安装不符", error_message);

            WorldColdRecoveredMigration candidate;
            candidate.payload_ = std::make_unique<WorldColdRecoveredMigration::Payload>();
            auto& next = *candidate.payload_;
            auto restored = CreateRuntime(source_cp, source_installation, &next.source, error_message);
            if (restored != Code::SUCCESS) return restored;
            restored = CreateRuntime(target_cp, target_installation, &next.target, error_message);
            if (restored != Code::SUCCESS) return restored;
            if (next.source->ExportCheckpoint() != source_cp || next.target->ExportCheckpoint() != target_cp ||
                next.source->GetDispatchPolicy() != source_shape.dispatch ||
                next.target->GetDispatchPolicy() != target_shape.dispatch ||
                next.source->GetCatalogLimits() != source_shape.catalog_limits ||
                next.target->GetCatalogLimits() != target_shape.catalog_limits)
                return Fail(Code::ERR_WORLD_CHECKPOINT_VERSION, "冷恢复实例与指定边界或安装形状不符", error_message);

            next.source_descriptor = *source.Describe();
            next.target_descriptor = *target_segment.Describe();
            next.source_shape = source_shape;
            next.target_shape = target_shape;
            next.link = *link.Describe();
            next.plan_bytes.assign(specified_plan_bytes.begin(), specified_plan_bytes.end());
            output->Swap(candidate);
            return Code::SUCCESS;
        } catch (const std::bad_alloc&) {
            return Fail(Code::ERR_WORLD_ALLOCATION_FAILED, "成对冷恢复准备分配失败", error_message);
        } catch (...) {
            return Fail(Code::ERR_WORLD_CHECKPOINT_INVALID, "成对冷恢复准备失败", error_message);
        }
    }
private:
    static Code Fail(Code code, const char* reason, std::string* error) noexcept {
        if (error) {
            try {
                *error = reason;
            } catch (...) {
                error->clear();
            }
        }
        return code;
    }
    static bool MatchesCheckpoint(const WorldMigrationRuntimeShape& shape, const WorldCheckpoint& cp) {
        return shape.address == cp.address && shape.profile == cp.profile && shape.time_domain == cp.time_domain &&
            shape.definition_version == cp.definition_version && shape.time_domain_version == cp.time_domain_version &&
            (shape.profile == WorldRuntimeProfile::RELATIONS
                ? (shape.relations && cp.relations.IsPresent() && *shape.relations == cp.relations.Get()->options)
                : (!shape.relations && !cp.relations.IsPresent()));
    }
    static bool MatchesDeclaration(const WorldMigrationRuntimeShape& shape, const WorldRuntimeInstallation& supplied) {
        return shape.address == supplied.address && shape.profile == supplied.profile &&
            shape.time_domain == supplied.time_domain && shape.definition_version == supplied.definition_version &&
            shape.time_domain_version == supplied.time_domain_version && shape.relations == supplied.relations;
    }
    static bool MatchesInstallation(const WorldMigrationRuntimeShape& shape, const WorldMigrationInstallationView& supplied) {
        if (const auto* ordinary = std::get_if<std::reference_wrapper<const WorldRuntimeInstallation>>(&supplied))
            return !shape.catalog_limits && shape.dispatch == WorldRuntimeDispatchPolicy{} &&
                MatchesDeclaration(shape, ordinary->get());
        const auto* catalog = std::get_if<std::reference_wrapper<const WorldRuntimeCatalogInstallation>>(&supplied);
        return catalog && shape.catalog_limits && *shape.catalog_limits == catalog->get().limits &&
            shape.dispatch == catalog->get().dispatch && MatchesDeclaration(shape, catalog->get().installation);
    }
    static bool MatchesTargetDefaults(const WorldMigrationInstallationView& supplied,
        std::span<const WorldMigrationRuleSelector> expected) {
        const auto* catalog = std::get_if<std::reference_wrapper<const WorldRuntimeCatalogInstallation>>(&supplied);
        if (!catalog) return false;
        const auto& defaults = catalog->get().installation.rules;
        if (defaults.size() != expected.size()) return false;
        for (const auto& selector : expected) {
            const auto found = defaults.find(selector.rule_id);
            if (found == defaults.end() || found->second.source != selector.source) return false;
        }
        return true;
    }
    static Code CreateRuntime(const WorldCheckpoint& cp, const WorldMigrationInstallationView& installation,
        std::unique_ptr<WorldRuntime>* output, std::string* error) {
        if (const auto* ordinary = std::get_if<std::reference_wrapper<const WorldRuntimeInstallation>>(&installation))
            return WorldRuntime::CreateFromCheckpoint(cp, ordinary->get(), output, error);
        return WorldRuntime::CreateFromCheckpointWithCatalog(cp,
            std::get<std::reference_wrapper<const WorldRuntimeCatalogInstallation>>(installation).get(), output, error);
    }
};

} // namespace worldloom::kernel
