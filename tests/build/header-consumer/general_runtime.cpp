#include <worldloom/package/world_package_general_runtime.hpp>

int main() {
    using namespace worldloom::package;
    WorldPackageGeneralRuntimeAddress address{1, 1, 1, 1, 1, std::numeric_limits<u64>::max()};
    WorldPackageReleaseDocument document;
    auto runtime = std::make_unique<worldloom::kernel::WorldRuntime>(worldloom::kernel::WorldAddress{2, 1});
    const auto* prior = runtime.get();
    const auto code = WorldPackageGeneralRuntimeFactory::CreateWithReleaseContent(document, {}, address, {}, &runtime);
    if (code != ErrorCode::ERR_WORLD_PACKAGE_GENERAL_RUNTIME_ADDRESS_INVALID || runtime.get() != prior) return 1;
    worldloom::kernel::DefinitionCatalog catalog;
    worldloom::kernel::VersionRef capability, mapping, world;
    if (InstallCapabilityContractSchema(catalog, {"consumer", "schema", "capability"}, catalog.Snapshot().Revision(), capability) != worldloom::kernel::DefinitionError::NONE) return 2;
    if (InstallCapabilityMappingSchema(catalog, {"consumer", "schema", "mapping"}, catalog.Snapshot().Revision(), mapping) != worldloom::kernel::DefinitionError::NONE) return 3;
    if (InstallNativeSemanticWorldSchema(catalog, {"consumer", "schema", "world"}, catalog.Snapshot().Revision(), world) != worldloom::kernel::DefinitionError::NONE) return 4;
    return 0;
}
