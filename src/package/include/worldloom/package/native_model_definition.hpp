#pragma once

#include <worldloom/narrative/class_operation.hpp>
#include <worldloom/narrative/field_class_defaults.hpp>
#include <worldloom/package/capability_contract.hpp>
#include <worldloom/package/world_model_registry.hpp>
#include <worldloom/kernel/world_persistence.hpp>
#include <charconv>

namespace worldloom::package {

using kernel::DefinitionBody;
using kernel::DefinitionCatalog;
using kernel::DefinitionDiagnostic;
using kernel::DefinitionError;
using kernel::DefinitionSnapshot;
using kernel::ResourceRef;
using kernel::VersionRef;
using core::Value;
using RuntimeError = worldloom::core::ErrorCode;
using NativeFieldKey = std::pair<std::string, std::string>;

struct NativeFieldBinding {
    NativeFieldKey key;
    std::uint32_t field_id = 0;
    worldloom::kernel::PropertyValueKind kind = worldloom::kernel::PropertyValueKind::NONE;
    bool operator==(const NativeFieldBinding&) const = default;
};

struct NativeFieldRequirement {
    NativeFieldKey key;
    worldloom::kernel::PropertyValueKind kind = worldloom::kernel::PropertyValueKind::NONE;
    std::string unit;
};

struct NativeCapabilityBinding {
    VersionRef reference;
    std::uint64_t rule_id = 0;
    std::string query;
};

struct NativeModelDescriptor {
    worldloom::package::WorldModelContract contract;
    VersionRef implementation, parameter_schema;
    std::vector<VersionRef> dependencies;
    std::vector<NativeFieldRequirement> fields;
    std::vector<NativeCapabilityBinding> capabilities;
};

struct NativeModelProvider {
    ResourceRef resource;
    NativeModelDescriptor descriptor;
    std::function<RuntimeError(const Value&, const std::vector<NativeFieldBinding>&,
        worldloom::package::WorldModelDefinition&, std::string*)> instantiate;
    std::function<RuntimeError(const Value&, const std::vector<NativeFieldBinding>&,
        const DefinitionSnapshot&, worldloom::package::WorldModelDefinition&, std::string*)> instantiate_with_catalog;
};

namespace native_definition_detail {

inline constexpr std::uint64_t kDefinitionRule = 0x57444c4445460001ULL;
using kernel::definition_detail::ToValue;
using kernel::definition_detail::Text;
using kernel::definition_detail::Parse;
using kernel::definition_detail::Fail;

inline Value UInt(std::uint64_t value) { return Value(std::to_string(value)); }
inline bool ReadUInt(const Value* value, std::uint64_t& output) noexcept {
    const auto* text = Text(value);
    if (!text || text->empty() || (text->size() > 1 && text->front() == '0')) return false;
    const auto parsed = std::from_chars(text->data(), text->data() + text->size(), output);
    return parsed.ec == std::errc{} && parsed.ptr == text->data() + text->size();
}
inline bool ReadKind(const Value* value, worldloom::kernel::PropertyValueKind& output) noexcept {
    std::uint64_t kind = 0;
    if (!ReadUInt(value, kind) || kind < 1 || kind > 5) return false;
    output = static_cast<worldloom::kernel::PropertyValueKind>(kind);
    return true;
}
inline bool ReadKey(const Value& value, NativeFieldKey& output) {
    const auto* component = Text(core::Member(value, "component"));
    const auto* field = Text(core::Member(value, "field"));
    if (!component || !field || !kernel::definition_detail::Identifier(*component) || !kernel::definition_detail::Identifier(*field)) return false;
    output = {*component, *field};
    return true;
}

inline Value ModelValue(const NativeModelDescriptor& model) {
    Value::Array dependencies, fields, capabilities;
    for (const auto& dependency : model.dependencies) dependencies.push_back(ToValue(dependency));
    for (const auto& field : model.fields) fields.emplace_back(Value::Object{
        {"component", Value(field.key.first)}, {"field", Value(field.key.second)},
        {"kind", UInt(static_cast<std::uint8_t>(field.kind))}, {"unit", Value(field.unit)}});
    for (const auto& capability : model.capabilities) capabilities.emplace_back(Value::Object{
        {"reference", ToValue(capability.reference)}, {"rule", UInt(capability.rule_id)}, {"query", Value(capability.query)}});
    return Value(Value::Object{{"format", Value("worldloom.native-model/1")},
        {"contract", Value(worldloom::package::model_detail::Canonical(model.contract))},
        {"implementation", ToValue(model.implementation)}, {"parameter_schema", ToValue(model.parameter_schema)},
        {"dependencies", Value(std::move(dependencies))}, {"fields", Value(std::move(fields))},
        {"capabilities", Value(std::move(capabilities))}});
}

inline bool CheckDescriptor(const NativeModelDescriptor& model) {
    if (!kernel::definition_detail::Valid(model.implementation) || !kernel::definition_detail::Valid(model.parameter_schema) ||
        model.implementation.resource.kind != "artifact" || model.parameter_schema.resource.kind != "schema" ||
        model.contract.profile != worldloom::kernel::WorldRuntimeProfile::RELATIONS || model.capabilities.empty() ||
        model.capabilities.size() > 128 || model.fields.size() > 4096 ||
        model.dependencies.size() != model.contract.dependencies.size() || model.contract.rule_sources.contains(kDefinitionRule)) return false;
    worldloom::package::WorldModelContract parsed;
    if (!worldloom::package::model_detail::ReadContract(worldloom::package::model_detail::Canonical(model.contract), &parsed)) return false;
    for (std::size_t i = 0; i < model.dependencies.size(); ++i) {
        const auto& ref = model.dependencies[i];
        if (!kernel::definition_detail::Valid(ref) || ref.resource.kind != "model" ||
            ref.resource.id != model.contract.dependencies[i].id || ref.version != std::to_string(model.contract.dependencies[i].version)) return false;
    }
    std::set<NativeFieldKey> fields;
    for (const auto& field : model.fields) {
        if (!kernel::definition_detail::Identifier(field.key.first) || !kernel::definition_detail::Identifier(field.key.second) ||
            !core::ValidUtf8(field.unit, 256) || static_cast<unsigned>(field.kind) < 1 || static_cast<unsigned>(field.kind) > 5 ||
            !fields.insert(field.key).second) return false;
    }
    std::set<VersionRef> capabilities;
    for (const auto& capability : model.capabilities) {
        if (!kernel::definition_detail::Valid(capability.reference) || capability.reference.resource.kind != "capability" ||
            !capabilities.insert(capability.reference).second || (capability.rule_id == 0) == capability.query.empty()) return false;
        if (capability.rule_id && !model.contract.rule_sources.contains(capability.rule_id)) return false;
        if (!capability.query.empty() && std::none_of(model.contract.queries.begin(), model.contract.queries.end(),
            [&](const auto& query) { return query.id == capability.query; })) return false;
    }
    return true;
}

inline bool ReadDescriptor(const kernel::DefinitionEntry& entry, NativeModelDescriptor& output) {
    if (entry.record || entry.reference.resource.kind != "model") return false;
    Value value;
    const auto decoded = core::DecodeValue(entry.bytes, value);
    if (decoded == core::ValueError::ALLOCATION_FAILED) throw std::bad_alloc();
    if (decoded != core::ValueError::NONE) return false;
    const auto* format = Text(core::Member(value, "format"));
    const auto* contract = Text(core::Member(value, "contract"));
    const auto* implementation = core::Member(value, "implementation");
    const auto* parameter_schema = core::Member(value, "parameter_schema");
    const auto* dependencies_value = core::Member(value, "dependencies");
    const auto* fields_value = core::Member(value, "fields");
    const auto* capabilities_value = core::Member(value, "capabilities");
    if (!format || *format != "worldloom.native-model/1" || !contract || !implementation || !parameter_schema ||
        !dependencies_value || !fields_value || !capabilities_value || !Parse(*implementation, output.implementation) ||
        !Parse(*parameter_schema, output.parameter_schema) || !worldloom::package::model_detail::ReadContract(*contract, &output.contract)) return false;
    const auto* dependencies = std::get_if<Value::Array>(&dependencies_value->data);
    const auto* fields = std::get_if<Value::Array>(&fields_value->data);
    const auto* capabilities = std::get_if<Value::Array>(&capabilities_value->data);
    if (!dependencies || !fields || !capabilities) return false;
    for (const auto& dependency : *dependencies) {
        VersionRef ref;
        if (!Parse(dependency, ref)) return false;
        output.dependencies.push_back(std::move(ref));
    }
    for (const auto& item : *fields) {
        NativeFieldRequirement field;
        const auto* unit = Text(core::Member(item, "unit"));
        if (!ReadKey(item, field.key) || !ReadKind(core::Member(item, "kind"), field.kind) || !unit) return false;
        field.unit = *unit;
        output.fields.push_back(std::move(field));
    }
    for (const auto& item : *capabilities) {
        NativeCapabilityBinding capability;
        const auto* reference = core::Member(item, "reference");
        const auto* query = Text(core::Member(item, "query"));
        if (!reference || !query || !Parse(*reference, capability.reference) || !ReadUInt(core::Member(item, "rule"), capability.rule_id)) return false;
        capability.query = *query;
        output.capabilities.push_back(std::move(capability));
    }
    if (!CheckDescriptor(output) || entry.reference.resource.id != output.contract.key.id ||
        entry.reference.version != std::to_string(output.contract.key.version)) return false;
    std::vector<std::uint8_t> bytes;
    const auto encoded = core::EncodeValue(ModelValue(output), bytes);
    if (encoded == core::ValueError::ALLOCATION_FAILED) throw std::bad_alloc();
    return encoded == core::ValueError::NONE && bytes == entry.bytes;
}

inline VersionRef ProviderReference(const NativeModelProvider& provider) {
    std::vector<std::uint8_t> bytes;
    const auto encoded = core::EncodeValue(ModelValue(provider.descriptor), bytes);
    if (encoded == core::ValueError::ALLOCATION_FAILED) throw std::bad_alloc();
    if (encoded != core::ValueError::NONE) return {};
    return {provider.resource, std::to_string(provider.descriptor.contract.key.version), kernel::definition_detail::Digest(bytes)};
}

inline bool DecodeOptions(const kernel::DefinitionEntry& entry, worldloom::kernel::RelationOptions& options) {
    if (entry.reference.resource.kind != "configuration" || entry.record) return false;
    worldloom::kernel::WorldCheckpoint checkpoint;
    const auto decoded = worldloom::kernel::WorldCheckpointCodec::Decode(entry.bytes, &checkpoint);
    if (decoded == RuntimeError::ERR_WORLD_ALLOCATION_FAILED) throw std::bad_alloc();
    if (decoded != RuntimeError::SUCCESS ||
        checkpoint.profile != worldloom::kernel::WorldRuntimeProfile::RELATIONS || !checkpoint.relations.IsPresent() ||
        checkpoint.address != worldloom::kernel::WorldAddress{1, 1} || checkpoint.time_domain != 1 ||
        checkpoint.definition_version != 1 || checkpoint.time_domain_version != 1 || checkpoint.time != 0 || checkpoint.revision != 0 ||
        !checkpoint.entities.empty() || !checkpoint.actions.empty() || !checkpoint.events.empty()) return false;
    options = checkpoint.relations.Get()->options;
    return true;
}

} // namespace native_definition_detail

inline DefinitionError RegisterNativeModelArtifact(DefinitionCatalog& catalog, const NativeModelProvider& provider,
                                                   std::uint64_t expected_revision, VersionRef& output,
                                                   DefinitionDiagnostic* diagnostic = nullptr) noexcept {
    using namespace native_definition_detail;
    try {
        if (provider.resource.kind != "model" || provider.resource.id != provider.descriptor.contract.key.id ||
            (!provider.instantiate && !provider.instantiate_with_catalog) || !CheckDescriptor(provider.descriptor))
            return Fail(diagnostic, DefinitionError::VALIDATION_FAILED, "model", "Native model descriptor or provider is invalid");
        const auto snapshot = catalog.Snapshot();
        if (!snapshot.Lookup(provider.descriptor.implementation) || !snapshot.Lookup(provider.descriptor.parameter_schema))
            return Fail(diagnostic, DefinitionError::MISSING_DEPENDENCY, "model", "Native model implementation or parameter schema is missing");
        for (const auto& capability : provider.descriptor.capabilities) if (!snapshot.Lookup(capability.reference))
            return Fail(diagnostic, DefinitionError::MISSING_DEPENDENCY, "capability", "Native capability artifact is missing");
        for (const auto& dependency : provider.descriptor.dependencies) if (!snapshot.Lookup(dependency))
            return Fail(diagnostic, DefinitionError::MISSING_DEPENDENCY, "model", "Native model dependency is missing");
        std::vector<std::uint8_t> bytes;
        const auto encoded = core::EncodeValue(ModelValue(provider.descriptor), bytes);
        if (encoded != core::ValueError::NONE)
            return Fail(diagnostic, encoded == core::ValueError::ALLOCATION_FAILED ? DefinitionError::ALLOCATION_FAILED : DefinitionError::INVALID_VALUE,
                        "model", "Native model descriptor encoding failed");
        auto reference = ProviderReference(provider);
        const auto result = catalog.RegisterArtifact(reference, bytes, expected_revision, {}, diagnostic);
        if (result == DefinitionError::NONE) output = std::move(reference);
        return result;
    } catch (const std::bad_alloc&) { return Fail(diagnostic, DefinitionError::ALLOCATION_FAILED, "model", "Native model descriptor allocation failed"); }
    catch (...) { return Fail(diagnostic, DefinitionError::VALIDATION_FAILED, "model", "Native model descriptor failed validation"); }
}

inline DefinitionError RegisterNativeRelationOptions(DefinitionCatalog& catalog, const ResourceRef& resource,
                                                     const worldloom::kernel::RelationOptions& options,
                                                     std::uint64_t expected_revision, VersionRef& output,
                                                     DefinitionDiagnostic* diagnostic = nullptr) noexcept {
    using namespace native_definition_detail;
    try {
        if (resource.kind != "configuration")
            return Fail(diagnostic, DefinitionError::INVALID_REFERENCE, "runtime_options", "Runtime options require a configuration resource");
        worldloom::kernel::WorldRuntime runtime({1, 1}, 1, 0, 1, 1, options);
        std::vector<std::uint8_t> bytes;
        const auto encoded = worldloom::kernel::WorldCheckpointCodec::Encode(runtime.ExportCheckpoint(), &bytes);
        if (encoded != RuntimeError::SUCCESS)
            return Fail(diagnostic, encoded == RuntimeError::ERR_WORLD_ALLOCATION_FAILED ? DefinitionError::ALLOCATION_FAILED : DefinitionError::INVALID_VALUE,
                        "runtime_options", "Native runtime options could not be encoded");
        VersionRef reference{resource, "1", kernel::definition_detail::Digest(bytes)};
        const auto result = catalog.RegisterArtifact(reference, bytes, expected_revision, {}, diagnostic);
        if (result == DefinitionError::NONE) output = std::move(reference);
        return result;
    } catch (const std::bad_alloc&) { return Fail(diagnostic, DefinitionError::ALLOCATION_FAILED, "runtime_options", "Runtime options allocation failed"); }
    catch (...) { return Fail(diagnostic, DefinitionError::VALIDATION_FAILED, "runtime_options", "Native runtime options are invalid"); }
}

} // namespace worldloom::package
