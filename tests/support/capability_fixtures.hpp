#pragma once

#include "definition_runtime_fixtures.hpp"

namespace worldloom::tests {

struct CapabilityFixture : RuntimeFixture {
    kernel::VersionRef capability_schema, mapping_schema, semantic_world_schema, meaning;

    CapabilityFixture() {
        auto& catalog = definitions.catalog;
        assert(package::InstallCapabilityContractSchema(catalog, {"test", "schema", "capability"},
            catalog.Snapshot().Revision(), capability_schema) == kernel::DefinitionError::NONE);
        assert(package::InstallCapabilityMappingSchema(catalog, {"test", "schema", "mapping"},
            catalog.Snapshot().Revision(), mapping_schema) == kernel::DefinitionError::NONE);
        assert(package::InstallNativeSemanticWorldSchema(catalog, {"test", "schema", "semantic-world"},
            catalog.Snapshot().Revision(), semantic_world_schema) == kernel::DefinitionError::NONE);
        meaning = InstallArtifact(catalog, "counter-meaning", "counter meaning/1");
    }

    package::CapabilityDomain Domain(std::string id, std::string minimum = "0", std::string maximum = "200") const {
        package::CapabilityDomain result;
        result.id = std::move(id); result.meaning = meaning; result.type = "integer"; result.unit = "count";
        result.minimum = core::Decimal{std::move(minimum)}; result.maximum = core::Decimal{std::move(maximum)};
        return result;
    }

    package::CapabilityContract Contract(std::string id, std::string input_maximum = "100") const {
        package::CapabilityContract result;
        result.identity = {"test", "capability", std::move(id)}; result.meaning = meaning;
        result.inputs = {Domain("count", "0", std::move(input_maximum))};
        result.output = Domain("value", "0", "1000");
        result.phases = {"query"}; result.results = {"known", "unknown", "unsupported"};
        result.retained = {meaning};
        return result;
    }

    kernel::VersionRef Publish(const package::CapabilityContract& contract, std::string version = "1") {
        return definitions.Publish(package::CapabilityContractBody(capability_schema, definitions.semantics, contract), std::move(version)).Record()->reference;
    }

    kernel::VersionRef Publish(const package::CapabilityMapping& mapping, std::string version = "1") {
        return definitions.Publish(package::CapabilityMappingBody(mapping_schema, definitions.semantics, mapping), std::move(version)).Record()->reference;
    }

    package::CapabilityMapping Mapping(std::string id) const {
        package::CapabilityMapping result;
        result.identity = {"test", "adapter", std::move(id)};
        result.source_meaning = result.target_meaning = meaning;
        result.source = result.target = Domain("value", "0", "1000");
        return result;
    }

    kernel::DefinitionBody SemanticBody(const package::NativeWorldDefinition& world) const {
        kernel::DefinitionBody body;
        assert(package::NativeWorldBody(world, semantic_world_schema, definitions.semantics, definitions.catalog.Snapshot(), body) == kernel::DefinitionError::NONE);
        return body;
    }

    package::NativeWorldDefinition SemanticWorld(const kernel::VersionRef& model, const kernel::VersionRef& wanted,
        const kernel::VersionRef& offered, std::vector<kernel::VersionRef> mappings = {}) const {
        auto world = World(model);
        package::NativeQueryBinding binding;
        binding.id = "counter.read"; binding.model = model; binding.requirement = wanted; binding.provider = offered;
        binding.mappings = std::move(mappings); binding.inputs = {{"count", {"stats", "count"}}};
        world.query_bindings = {binding};
        return world;
    }
};

} // namespace worldloom::tests
