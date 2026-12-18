#pragma once

#include "host_app.hpp"
#include <functional>
#include <set>

namespace worldloom::apps::authoring_pipeline {

// The Studio embeds bounded data blocks so portable definitions can use
// the full request envelope without changing the engine's default profiles.
[[nodiscard]] inline core::CommonLimits StudioLimits() {
    core::CommonLimits limits;
    limits.max_definition_bytes=limits.max_request_bytes;
    return limits;
}

[[nodiscard]] std::optional<BlueprintDescriptor> ReadBlueprint(
    std::string_view fallback_id, const core::Value& content, bool relations_semantics,
    std::string& error);

[[nodiscard]] core::Value EditorValue(const kernel::PropertyValue& property);
[[nodiscard]] core::Value EditorRule(const HostRuleSpec& rule);
[[nodiscard]] core::Value Entities(const HostedWorldSession& session, const kernel::WorldSnapshot& snapshot,
                                   const std::set<core::u64>* selected=nullptr);

struct PackageDraft {
    const package::LoadedWorldPackage* definition{};
    core::Value params{core::Value::Object{}};
    std::map<std::string, std::string> dependency_lock{};
    core::Value opening{};

    [[nodiscard]] core::Value Source() const;
    [[nodiscard]] bool Read(const package::CommonDraftRecord& draft,
                            const package::WorldPackageLoader& loader, std::string& error);
    [[nodiscard]] bool Prepare(const package::WorldPackageLoader& loader, kernel::WorldAddress address,
                               package::WorldPackageInstantiationResult& instance, std::string& error) const;
};

[[nodiscard]] bool InteractiveRule(const HostedWorldSession& session,kernel::RuleId rule);

using TrialProgress = std::function<void(const HostedWorldSession&,core::u64)>;
using SubmitAction = std::function<kernel::ActionReceipt(HostedWorldSession&, const kernel::ActionRequest&)>;
[[nodiscard]] bool ReplayInputs(HostedWorldSession& session,const core::Value::Array& inputs,
                                SubmitAction submit,std::string& error,core::Value::Array* outcomes=nullptr,TrialProgress progress={},
                                const std::atomic_bool* cancelled=nullptr);
[[nodiscard]] bool RunTrial(HostedWorldSession& session, const core::CommonSnapshotRef& draft,
                            const core::Value::Array& inputs, SubmitAction submit,
                            core::Value& result, std::string& error,const std::atomic_bool* cancelled=nullptr);

} // namespace worldloom::apps::authoring_pipeline
