#pragma once

#include "definition_fixtures.hpp"
#include <worldloom/package/definition_runtime.hpp>

namespace worldloom::tests {

struct RuntimeFixture {
    DefinitionFixture definitions;
    kernel::VersionRef world_schema, options, parameters, action, query;
    kernel::DefinitionLease entity_class;
    std::vector<std::shared_ptr<const package::NativeModelProvider>> providers;

    RuntimeFixture() {
        using namespace package;
        auto& catalog = definitions.catalog;
        assert(InstallNativeWorldSchema(catalog, {"test", "schema", "native-world"}, catalog.Snapshot().Revision(), world_schema) == kernel::DefinitionError::NONE);
        worldloom::kernel::RelationOptions relation_options;
        relation_options.limits.source = {"test.native-options", 1, 1};
        assert(RegisterNativeRelationOptions(catalog, {"test", "configuration", "relations"}, relation_options,
            catalog.Snapshot().Revision(), options) == kernel::DefinitionError::NONE);
        const std::string parameter_document = R"({"type":"object","additionalProperties":false,"required":["step"],"properties":{"step":{"type":"integer","minimum":1,"maximum":10}}})";
        const auto bytes = std::span<const std::uint8_t>(reinterpret_cast<const std::uint8_t*>(parameter_document.data()), parameter_document.size());
        parameters = {{"test", "schema", "counter-parameters"}, "1", kernel::definition_detail::Digest(bytes)};
        assert(catalog.RegisterArtifact(parameters, bytes, catalog.Snapshot().Revision(),
            [](const kernel::DefinitionBody& input, const kernel::DefinitionSnapshot&, core::Value& output,
               kernel::DefinitionDiagnostic* diagnostic, const kernel::ResourceRef*) {
                const auto* step = core::Member(input.content, "step");
                worldloom::kernel::PropertyValue converted;
                if (!kernel::definition_detail::ObjectSize(input.content, 1) || !step ||
                    !package::native_definition_detail::NativeValue(*step, worldloom::kernel::PropertyValueKind::SIGNED_INTEGER, converted))
                    return kernel::definition_detail::Fail(diagnostic, kernel::DefinitionError::VALIDATION_FAILED, "step", "Step must be an integer");
                const auto value = std::get<worldloom::core::i64>(converted.StorageValue());
                if (value < 1 || value > 10)
                    return kernel::definition_detail::Fail(diagnostic, kernel::DefinitionError::VALIDATION_FAILED, "step", "Step is outside its declared range");
                output = input.content;
                return kernel::DefinitionError::NONE;
            }) == kernel::DefinitionError::NONE);
        action = InstallArtifact(catalog, "counter.increment", "counter increment capability/1", "capability");
        query = InstallArtifact(catalog, "counter.query", "counter query capability/1", "capability");
        auto field = NumberField("3", "0", "20", "count");
        field.id = "count";
        field.type = "integer";
        entity_class = definitions.Publish(definitions.Body("counter-entity", {field}));
    }

    kernel::VersionRef AddModel(std::uint64_t version = 1) {
        using namespace package;
        const auto implementation = InstallArtifact(definitions.catalog, "counter-code-" + std::to_string(version),
            "counter native implementation " + std::to_string(version), "artifact");
        auto provider = std::make_shared<NativeModelProvider>();
        provider->resource = {"test", "model", "counter"};
        auto& descriptor = provider->descriptor;
        descriptor.implementation = implementation;
        descriptor.parameter_schema = parameters;
        auto& contract = descriptor.contract;
        contract.key = {"counter", version};
        contract.implementation_fingerprint = version;
        contract.time_unit = "tick";
        contract.checkpoint_schema = "WLC1.RELATIONS3";
        contract.random_policy = "none";
        contract.presentation_policy = "counter state";
        contract.queries = {{"counter.value", "stored counter", "count", worldloom::kernel::PropertyValueKind::SIGNED_INTEGER}};
        contract.retained_semantics = {"identity", "counter", "history"};
        contract.max_boundaries_per_request = 8;
        contract.rule_sources.emplace(37, worldloom::kernel::RuleImplementationSource{"counter.increment", version, version});
        descriptor.fields = {{{"stats", "count"}, worldloom::kernel::PropertyValueKind::SIGNED_INTEGER, "count"}};
        descriptor.capabilities = {{action, 37, ""}, {query, 0, "counter.value"}};
        provider->instantiate = [contract](const core::Value& parameters, const std::vector<NativeFieldBinding>& fields,
            worldloom::package::WorldModelDefinition& output, std::string*) {
            const auto field = std::find_if(fields.begin(), fields.end(), [](const auto& binding) {
                return binding.key == NativeFieldKey{"stats", "count"};
            });
            worldloom::kernel::PropertyValue step;
            const auto* parameter = core::Member(parameters, "step");
            if (field == fields.end() || !parameter || !native_definition_detail::NativeValue(*parameter, worldloom::kernel::PropertyValueKind::SIGNED_INTEGER, step))
                return RuntimeError::ERR_WORLD_DEFINITION_INVALID;
            const auto field_id = field->field_id;
            const auto increment = std::get<worldloom::core::i64>(step.StorageValue()) * static_cast<worldloom::core::i64>(contract.key.version);
            worldloom::package::WorldModelDefinition model;
            model.contract = contract;
            model.bind = [contract, field_id, increment](worldloom::kernel::WorldRuntime& runtime, std::string*) {
                return runtime.RegisterRule(37, [field_id, increment](const worldloom::kernel::ActionSnapshot& snapshot) {
                    worldloom::kernel::ActionEvaluation result;
                    result.state = worldloom::kernel::ActionState::COMPLETED;
                    result.mutations.push_back({snapshot.request.target, field_id, worldloom::kernel::MutationOp::ADD, worldloom::kernel::PropertyValue(increment)});
                    return result;
                }, contract.rule_sources.at(37));
            };
            model.validate_checkpoint = [field_id](const worldloom::kernel::WorldCheckpoint& checkpoint, std::string*) {
                const auto entity = checkpoint.entities.find({10});
                if (entity == checkpoint.entities.end() || !entity->second.fields.contains(field_id)) return RuntimeError::ERR_WORLD_DEFINITION_INVALID;
                return entity->second.fields.at(field_id).Kind() == worldloom::kernel::PropertyValueKind::SIGNED_INTEGER ? RuntimeError::SUCCESS : RuntimeError::ERR_WORLD_DEFINITION_INVALID;
            };
            model.query = [field_id](const worldloom::kernel::WorldSnapshot& snapshot, worldloom::kernel::PersistentIdentity subject,
                std::string_view, worldloom::package::WorldModelQueryResult* output, std::string*) {
                output->value = snapshot.ReadField(subject, field_id);
                output->knowledge = output->value ? worldloom::package::WorldModelKnowledge::KNOWN : worldloom::package::WorldModelKnowledge::UNKNOWN;
                output->source = "counter state";
                return RuntimeError::SUCCESS;
            };
            model.evolution.next_boundary = [](const worldloom::kernel::WorldRuntime& runtime, worldloom::kernel::WorldTime target,
                std::optional<worldloom::kernel::WorldTime>* next, std::string*) {
                *next = runtime.GetWorldTime() < target ? std::optional<worldloom::kernel::WorldTime>(runtime.GetWorldTime() + 1) : std::nullopt;
                return RuntimeError::SUCCESS;
            };
            model.evolution.process_due = [](worldloom::kernel::WorldRuntime& runtime, worldloom::kernel::WorldTime time, std::string*) {
                worldloom::kernel::ActionRequest request;
                request.address = runtime.GetAddress();
                request.actor = {10}; request.target = {10}; request.rule_id = 37; request.at_time = time;
                const auto receipt = runtime.SubmitAction(request);
                return receipt.Succeeded() ? RuntimeError::SUCCESS : receipt.error_code;
            };
            model.evolution.complete_actions = [](worldloom::kernel::WorldRuntime&, worldloom::kernel::WorldTime, std::string*) { return RuntimeError::SUCCESS; };
            output = std::move(model);
            return RuntimeError::SUCCESS;
        };
        kernel::VersionRef reference;
        assert(RegisterNativeModelArtifact(definitions.catalog, *provider, definitions.catalog.Snapshot().Revision(), reference) == kernel::DefinitionError::NONE);
        providers.push_back(provider);
        return reference;
    }

    package::NativeWorldDefinition World(const kernel::VersionRef& model, std::string step = "2") const {
        package::NativeWorldDefinition world;
        world.identity = {"test", "definition", "native-counter-world"};
        world.runtime_options = options;
        world.authority = 10;
        world.fields = {{{"stats", "count"}, 7, worldloom::kernel::PropertyValueKind::SIGNED_INTEGER}};
        world.entities = {{10, entity_class.Record()->reference, {}}};
        world.models = {{model, core::Value(core::Value::Object{{"step", core::Value(core::Decimal{std::move(step)})}})}};
        world.requirements = {{model, action}, {model, query}};
        return world;
    }

    kernel::DefinitionBody Body(const package::NativeWorldDefinition& world) const {
        kernel::DefinitionBody body;
        assert(package::NativeWorldBody(world, world_schema, definitions.semantics, definitions.catalog.Snapshot(), body) == kernel::DefinitionError::NONE);
        return body;
    }

    kernel::DefinitionLease PublishWorld(const package::NativeWorldDefinition& world, std::string version = "1") {
        return definitions.Publish(Body(world), std::move(version));
    }

    package::NativeRuntimeContext Context(worldloom::kernel::WorldAddress address = {501, 1}) const {
        package::NativeRuntimeContext context;
        context.address = address;
        context.providers = providers;
        context.adoption.authority = {10};
        context.adoption.authorize = [](const worldloom::kernel::WorldSnapshot& snapshot, worldloom::kernel::PersistentIdentity authority,
            std::span<const worldloom::package::WorldModelKey> models, std::string*) {
            return snapshot.HasEntity(authority) && authority.value == 10 && !models.empty() ? package::RuntimeError::SUCCESS : package::RuntimeError::ERR_WORLD_DEFINITION_INVALID;
        };
        return context;
    }
};

inline std::int64_t Count(const package::DefinitionRuntimeSession& session) {
    return std::get<worldloom::core::i64>(session.Snapshot().ReadField({10}, 7)->StorageValue());
}

} // namespace worldloom::tests
