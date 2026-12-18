#pragma once

#include <worldloom/core/types.hpp>
#include <worldloom/core/value.hpp>

#include <map>
#include <string>
#include <string_view>

namespace worldloom::kernel {struct WorldCheckpoint; struct WorldSnapshot;}

namespace worldloom::package {
struct WorldPackageInstantiationResult;
struct LoadedWorldPackage;
class WorldPackageLoader;
}

namespace worldloom::apps {
struct HostedWorldSession;

namespace authoring_package {

[[nodiscard]] bool Supported(const package::LoadedWorldPackage& package);
[[nodiscard]] core::Value Metadata(const package::LoadedWorldPackage& package);
[[nodiscard]] core::Value CatalogEntry(const package::LoadedWorldPackage& package);
[[nodiscard]] bool Prepare(const package::WorldPackageLoader& loader, const package::LoadedWorldPackage& package,
                           core::Value& proposal, HostedWorldSession& scene, core::Value& content,
                           std::string& error, bool nearby);
[[nodiscard]] bool ApplyOpening(package::WorldPackageInstantiationResult& instance,
                                const package::LoadedWorldPackage& package, const core::Value& opening,
                                std::string& error, core::Value* adjusted = nullptr);
[[nodiscard]] bool ApplyEdit(HostedWorldSession& scene, const package::LoadedWorldPackage* package,
                             const kernel::WorldCheckpoint* base, const core::Value& edit,
                             core::Value& before, std::string& error);
[[nodiscard]] bool ExpandProposal(const HostedWorldSession& scene,const package::LoadedWorldPackage& package,
                                  const core::Value& original,const core::Value& requested,
                                  core::Value::Array& changes,std::string& error);
[[nodiscard]] bool MatchesProposal(const HostedWorldSession& scene, const package::LoadedWorldPackage* package,
                                   const core::Value& edit);
void Describe(const HostedWorldSession& scene, const package::LoadedWorldPackage* package,
              const core::Value& request, core::Value::Object& result);

} // namespace authoring_package
} // namespace worldloom::apps
