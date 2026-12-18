#pragma once

#include "host_app.hpp"
#include <functional>

namespace worldloom::apps::authoring {

// Only the explicit edit batches belong to the saved draft. A running trial
// owns its model bindings and projection, outside the live scheduler and WAL.
struct Trial {
    std::string revision;
    std::shared_ptr<const kernel::WorldCheckpoint> base;
    std::unique_ptr<HostedWorldSession> scene;
    bool simulated{};
};

struct TrialJudgement {
    std::function<bool(const HostedWorldSession&,std::string&)> measure;
    core::Value delivery{};
};

struct EvaluationBoundary {
    Trial state;
    core::Value definition;
    std::shared_ptr<const kernel::WorldCheckpoint> current;

    [[nodiscard]] std::unique_ptr<HostedWorldSession> Prepare(
        const package::WorldPackageLoader& loader,const core::Value& requested,
        const std::string& base,core::Value* batch,std::string& error) const;
};

[[nodiscard]] std::unique_ptr<HostedWorldSession> Isolate(const HostedWorldSession& session);
[[nodiscard]] bool BindHistory(HostedWorldSession& session,const HostSavedCheckpoint& record,
                               const kernel::WorldCheckpoint& checkpoint,std::string& error);
[[nodiscard]] bool InstallRuntime(const package::WorldPackageLoader& loader, HostedWorldSession& session,
                                  const kernel::WorldCheckpoint& checkpoint, std::string& error);
[[nodiscard]] std::string DefinitionId(const core::Value& proposal);
[[nodiscard]] bool CompileDefinition(const core::Value& edit,core::Value& content,std::string& error);
[[nodiscard]] bool ApplyDefinition(HostedWorldSession& scene,const core::Value& edit,core::Value& before,
                                   std::string& error);
[[nodiscard]] bool StepPackage(HostedWorldSession& session, std::string& error);
[[nodiscard]] bool BindPreview(HostedWorldSession& session, const package::LoadedWorldPackage& definition,
                 package::WorldPackageInstantiationResult instance,std::string& error);
[[nodiscard]] core::Value DescribeOpening(const HostedWorldSession& session,const package::LoadedWorldPackage* package);
[[nodiscard]] bool RunPreview(HostedWorldSession& session, core::u64 steps,
                              core::Value& initial, core::Value& preview, std::string& error,
                              const package::LoadedWorldPackage* package,
                              const std::atomic_bool* cancelled = nullptr,core::u64* advanced = nullptr,
                              Measurements* measurements=nullptr);
[[nodiscard]] core::Value ExactValue(const kernel::PropertyValue& value);
[[nodiscard]] bool MatchOrCapture(core::Value& before, core::Value current, std::string& error);

// A durable adoption ties the draft head and any changed declarative rules
// to the exact WLC1 installed by the live world's ordinary checkpoint rotation.
[[nodiscard]] bool ReadAdoptionTarget(const std::filesystem::path& dir, const HostedWorldSession& world,
                                    core::Value& manifest, bool& found);
[[nodiscard]] bool PrepareAdoption(const std::filesystem::path& dir, core::Value& manifest,
                                  const HostedWorldSession& scene, const core::CommonSnapshotRef& head,
                                  const kernel::WorldCheckpoint& checkpoint,const core::Value& closed, std::string& error);
[[nodiscard]] bool FinishAdoption(const std::filesystem::path& dir, core::Value& manifest,
                                 package::AuthoringWorkbenchService& workbench);
[[nodiscard]] bool RecoverAdoption(const std::filesystem::path& dir, core::Value& manifest,
                                  const std::filesystem::path& checkpoint,
                                  package::AuthoringWorkbenchService& workbench);

} // namespace worldloom::apps::authoring
