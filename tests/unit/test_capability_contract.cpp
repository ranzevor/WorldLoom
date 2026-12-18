#include "../support/capability_fixtures.hpp"
#include <worldloom/package/world_package_general_runtime.hpp>
#include <fstream>
#include <iostream>

using namespace worldloom;
using namespace worldloom::package;

void TestDirectionalDomainsAndSemanticIdentity() {
    tests::CapabilityFixture fixture;
    const auto wanted = fixture.Publish(fixture.Contract("wanted", "100"));
    const auto broad = fixture.Publish(fixture.Contract("broad", "200"));
    const auto narrow = fixture.Publish(fixture.Contract("narrow", "50"));
    CapabilityCompatibilityReport report;
    const Value context(Value::Object{{"purpose", Value("read")}});
    assert(CheckCapabilityCompatibility(fixture.definitions.catalog.Snapshot(), wanted, broad, {}, context, report) == kernel::DefinitionError::NONE);
    assert(report.status == CompatibilityStatus::SATISFIED);
    const auto original_id = report.input_id;
    assert(CheckCapabilityCompatibility(fixture.definitions.catalog.Snapshot(), wanted, narrow, {}, context, report) == kernel::DefinitionError::NONE);
    assert(report.status == CompatibilityStatus::UNSATISFIED && report.issues.front().first == "inputs/count");
    assert(CheckCapabilityCompatibility(fixture.definitions.catalog.Snapshot(), narrow, broad, {}, context, report) == kernel::DefinitionError::NONE);
    assert(report.status == CompatibilityStatus::SATISFIED && report.input_id != original_id);
    auto other = fixture.Contract("different-meaning", "200");
    other.meaning = tests::InstallArtifact(fixture.definitions.catalog, "total-resource", "total including reservations/1");
    other.output.meaning = other.meaning;
    const auto different = fixture.Publish(other);
    assert(CheckCapabilityCompatibility(fixture.definitions.catalog.Snapshot(), wanted, different, {}, context, report) == kernel::DefinitionError::NONE);
    assert(report.status == CompatibilityStatus::NEEDS_ADAPTATION);
    assert(CheckCapabilityCompatibility(fixture.definitions.catalog.Snapshot(), wanted, broad, {}, Value("changed context"), report) == kernel::DefinitionError::NONE);
    assert(report.input_id != original_id);
    auto retained = fixture.Contract("missing-history", "200");
    retained.retained.clear();
    const auto without_history = fixture.Publish(retained);
    assert(CheckCapabilityCompatibility(fixture.definitions.catalog.Snapshot(), wanted, without_history, {}, context, report) == kernel::DefinitionError::NONE);
    assert(report.status == CompatibilityStatus::NEEDS_MIGRATION);
    auto missing = wanted;
    missing.version = "missing";
    assert(CheckCapabilityCompatibility(fixture.definitions.catalog.Snapshot(), missing, broad, {}, context, report) == kernel::DefinitionError::NONE);
    assert(report.status == CompatibilityStatus::INCOMPLETE && !report.issues.empty());
    auto input_units = fixture.Contract("input-units", "200");
    input_units.inputs.front().unit = "other-unit";
    const auto input_unit_ref = fixture.Publish(input_units);
    assert(CheckCapabilityCompatibility(fixture.definitions.catalog.Snapshot(), wanted, input_unit_ref, {}, context, report) == kernel::DefinitionError::NONE);
    assert(report.status == CompatibilityStatus::NEEDS_ADAPTATION);
}

void TestMappingsPrecisionAndErrorPropagation() {
    tests::CapabilityFixture fixture;
    auto requirement = fixture.Contract("seconds");
    requirement.output = fixture.Domain("value", "0", "2");
    requirement.output.unit = "s";
    const auto wanted = fixture.Publish(requirement);
    auto provision = fixture.Contract("milliseconds", "200");
    provision.output = fixture.Domain("value", "0", "2000"); provision.output.unit = "ms";
    const auto broad = fixture.Publish(provision);
    auto mapping = fixture.Mapping("milliseconds-to-seconds");
    mapping.source = provision.output; mapping.target = requirement.output; mapping.scale = core::Decimal{"0.001"};
    const auto adapter = fixture.Publish(mapping);
    CapabilityCompatibilityReport report;
    assert(CheckCapabilityCompatibility(fixture.definitions.catalog.Snapshot(), wanted, broad, {adapter}, Value{}, report) == kernel::DefinitionError::NONE);
    assert(report.status == CompatibilityStatus::UNSATISFIED);
    Value output("preserved");
    assert(MapCapabilityValue(fixture.definitions.catalog.Snapshot(), {adapter}, Value(core::Decimal{"1000"}), output) == kernel::DefinitionError::NONE);
    assert(std::get<core::Decimal>(output.data).text == "1e0");
    output = Value("preserved");
    assert(MapCapabilityValue(fixture.definitions.catalog.Snapshot(), {adapter}, Value(core::Decimal{"1250"}), output) == kernel::DefinitionError::VALIDATION_FAILED);
    assert(std::get<std::string>(output.data) == "preserved");
    provision.output.allowed = std::vector<Value>{Value(core::Decimal{"1000"}), Value(core::Decimal{"2000"})};
    const auto quantized = fixture.Publish(provision, "2");
    assert(CheckCapabilityCompatibility(fixture.definitions.catalog.Snapshot(), wanted, quantized, {adapter}, Value{}, report) == kernel::DefinitionError::NONE);
    assert(report.status == CompatibilityStatus::SATISFIED);

    auto tolerance = fixture.Contract("tolerance"); tolerance.absolute_error = core::Decimal{"0.10"};
    const auto tolerance_ref = fixture.Publish(tolerance);
    auto source = fixture.Contract("approximate");
    const auto source_ref = fixture.Publish(source);
    auto first = fixture.Mapping("error-first"); first.absolute_error = core::Decimal{"0.06"};
    auto second = fixture.Mapping("error-second"); second.absolute_error = core::Decimal{"0.06"};
    const auto one = fixture.Publish(first), two = fixture.Publish(second);
    assert(CheckCapabilityCompatibility(fixture.definitions.catalog.Snapshot(), tolerance_ref, source_ref, {one, two}, Value{}, report) == kernel::DefinitionError::NONE);
    assert(report.status == CompatibilityStatus::UNSATISFIED && report.absolute_error.text == "12e-2");
    first.absolute_error = second.absolute_error = core::Decimal{"0.04"};
    const auto revised_one = fixture.Publish(first, "2"), revised_two = fixture.Publish(second, "2");
    assert(CheckCapabilityCompatibility(fixture.definitions.catalog.Snapshot(), tolerance_ref, source_ref, {revised_one, revised_two}, Value{}, report) == kernel::DefinitionError::NONE);
    assert(report.status == CompatibilityStatus::SATISFIED && report.absolute_error.text == "8e-2");
    auto scaled = fixture.Mapping("error-scaled"); scaled.scale = core::Decimal{"-2"};
    scaled.offset = core::Decimal{"2000"}; scaled.source.maximum = core::Decimal{"1000"}; scaled.target.maximum = core::Decimal{"2000"};
    scaled.absolute_error = core::Decimal{"0.01"};
    const auto scaled_ref = fixture.Publish(scaled);
    assert(MapCapabilityValue(fixture.definitions.catalog.Snapshot(), {scaled_ref}, Value(core::Decimal{"7"}), output) == kernel::DefinitionError::NONE);
    assert(std::get<core::Decimal>(output.data).text == "1986e0");
    auto fractional = fixture.Mapping("fractional");
    fractional.target.type = "number"; fractional.target.unit = "kcount"; fractional.target.maximum = core::Decimal{"1"};
    fractional.scale = core::Decimal{"0.001"};
    auto reverse = fixture.Mapping("reverse");
    reverse.source = fractional.target; reverse.target = source.output; reverse.scale = core::Decimal{"1000"};
    const auto fractional_ref = fixture.Publish(fractional), reverse_ref = fixture.Publish(reverse);
    assert(CheckCapabilityCompatibility(fixture.definitions.catalog.Snapshot(), source_ref, source_ref,
        {fractional_ref, reverse_ref}, Value{}, report) == kernel::DefinitionError::NONE);
    assert(report.status == CompatibilityStatus::SATISFIED);
    assert(MapCapabilityValue(fixture.definitions.catalog.Snapshot(), {fractional_ref, reverse_ref}, Value(core::Decimal{"7"}), output) == kernel::DefinitionError::NONE);
    assert(std::get<core::Decimal>(output.data).text == "7e0");
}

void TestContractCanonicalizationAndAtomicPublication() {
    tests::CapabilityFixture fixture;
    auto contract = fixture.Contract("canonical");
    contract.output.allowed = std::vector<Value>{Value(core::Decimal{"2.0"}), Value(core::Decimal{"1.00"})};
    auto body = CapabilityContractBody(fixture.capability_schema, fixture.definitions.semantics, contract);
    kernel::CompiledDefinition first, second;
    assert(fixture.definitions.catalog.Compile(body, first) == kernel::DefinitionError::NONE);
    std::reverse(contract.output.allowed->begin(), contract.output.allowed->end());
    std::reverse(contract.results.begin(), contract.results.end());
    assert(fixture.definitions.catalog.Compile(CapabilityContractBody(fixture.capability_schema, fixture.definitions.semantics, contract), second) == kernel::DefinitionError::NONE);
    assert(first.content_id == second.content_id);
    const auto before = fixture.definitions.catalog.Snapshot();
    body.dependencies.clear();
    second.content_id = "preserved";
    assert(fixture.definitions.catalog.Compile(body, second) == kernel::DefinitionError::MISSING_DEPENDENCY);
    assert(second.content_id == "preserved" && fixture.definitions.catalog.Snapshot().Revision() == before.Revision());
    kernel::DefinitionBatchResult published;
    const std::array<kernel::DefinitionPublication, 1> records{{{contract.identity, "1",
        CapabilityContractBody(fixture.capability_schema, fixture.definitions.semantics, contract), fixture.definitions.operation}}};
    assert(fixture.definitions.catalog.PublishBatch({}, records, before.Revision(), published) == kernel::DefinitionError::NONE);
    assert(published.definitions.size() == 1 && published.definitions.front().Record()->reference.content_id == first.content_id);
}

void TestNativeCompilationQueryAndRestore() {
    tests::CapabilityFixture fixture;
    const auto offered = fixture.Publish(fixture.Contract("offered", "200"));
    const auto wanted = fixture.Publish(fixture.Contract("wanted", "100"));
    fixture.query = offered;
    const auto model = fixture.AddModel();
    auto world = fixture.SemanticWorld(model, wanted, offered);
    const auto definition = fixture.definitions.Publish(fixture.SemanticBody(world));
    std::unique_ptr<DefinitionRuntimeSession> runtime;
    assert(DefinitionRuntimeFactory::Create(fixture.definitions.catalog, definition, fixture.Context(), &runtime) == RuntimeError::SUCCESS);
    std::shared_ptr<const NativeCapabilityQueryResult> result;
    assert(runtime->QueryCapability("counter.read", {10}, &result) == RuntimeError::SUCCESS);
    assert(std::get<core::Decimal>(result->value->data).text == "3e0");
    assert(result->requirement == wanted && result->provider == offered && !result->check_id.empty());
    const auto* reports = runtime->CompatibilityReports();
    assert(reports && std::get<Value::Array>(reports->data).size() == 1);
    const auto original_check = result->check_id;
    std::unique_ptr<DefinitionRuntimeSession> preview;
    assert(worldloom::package::WorldPackagePreviewSessionFactory::CreateFromDefinition(fixture.definitions.catalog,
        definition, fixture.Context({502, 1}), &preview) == RuntimeError::SUCCESS);
    assert(preview->QueryCapability("counter.read", {10}, &result) == RuntimeError::SUCCESS);
    assert(result->native->address == worldloom::kernel::WorldAddress(502, 1) && result->check_id == original_check);
    std::vector<std::uint8_t> saved;
    assert(runtime->Save(saved) == RuntimeError::SUCCESS);
    tests::CapabilityFixture installed;
    installed.query = installed.Publish(installed.Contract("offered", "200"));
    assert(installed.query == offered);
    installed.AddModel();
    std::unique_ptr<DefinitionRuntimeSession> restored;
    assert(DefinitionRuntimeFactory::Restore(saved, installed.definitions.catalog, installed.Context(), &restored) == RuntimeError::SUCCESS);
    assert(restored->QueryCapability("counter.read", {10}, &result) == RuntimeError::SUCCESS);
    assert(result->check_id == original_check && restored->Checkpoint() == runtime->Checkpoint());
    world.models.front().parameters = Value(Value::Object{{"step", Value(core::Decimal{"3"})}});
    const auto changed = fixture.definitions.Publish(fixture.SemanticBody(world), "2");
    assert(DefinitionRuntimeFactory::Create(fixture.definitions.catalog, changed, fixture.Context(), &restored) == RuntimeError::SUCCESS);
    assert(restored->QueryCapability("counter.read", {10}, &result) == RuntimeError::SUCCESS);
    assert(result->check_id != original_check);
    auto too_wide = fixture.Contract("too-wide", "300");
    world.query_bindings.front().requirement = fixture.Publish(too_wide);
    kernel::CompiledDefinition output; output.content_id = "preserved";
    assert(fixture.definitions.catalog.Compile(fixture.SemanticBody(world), output) == kernel::DefinitionError::VALIDATION_FAILED);
    assert(output.content_id == "preserved");
    kernel::DefinitionBody legacy;
    assert(NativeWorldBody(world, fixture.world_schema, fixture.definitions.semantics, fixture.definitions.catalog.Snapshot(), legacy) == kernel::DefinitionError::UNSUPPORTED_SCHEMA);
}

void TestNativeMappedQueryAndInputGuard() {
    tests::CapabilityFixture fixture;
    auto offered = fixture.Contract("large-counter", "2000");
    offered.output = fixture.Domain("value", "0", "2000");
    offered.output.allowed = std::vector<Value>{Value(core::Decimal{"1000"}), Value(core::Decimal{"2000"})};
    const auto offered_ref = fixture.Publish(offered);
    auto wanted = offered; wanted.identity.id = "small-counter";
    wanted.inputs.front().maximum = core::Decimal{"1200"};
    wanted.output = fixture.Domain("value", "0", "2"); wanted.output.unit = "kcount";
    const auto wanted_ref = fixture.Publish(wanted);
    auto mapping = fixture.Mapping("scale-counter");
    mapping.source = offered.output; mapping.source.allowed.reset();
    mapping.target = wanted.output; mapping.scale = core::Decimal{"0.001"};
    const auto mapping_ref = fixture.Publish(mapping);
    auto field = tests::NumberField("1000", "0", "2000", "count"); field.id = "count"; field.type = "integer";
    fixture.entity_class = fixture.definitions.Publish(fixture.definitions.Body("large-entity", {field}));
    fixture.query = offered_ref;
    const auto model = fixture.AddModel();
    auto world = fixture.SemanticWorld(model, wanted_ref, offered_ref, {mapping_ref});
    const auto definition = fixture.definitions.Publish(fixture.SemanticBody(world));
    std::unique_ptr<DefinitionRuntimeSession> runtime;
    assert(DefinitionRuntimeFactory::Create(fixture.definitions.catalog, definition, fixture.Context(), &runtime) == RuntimeError::SUCCESS);
    std::shared_ptr<const NativeCapabilityQueryResult> result;
    assert(runtime->QueryCapability("counter.read", {10}, &result) == RuntimeError::SUCCESS);
    assert(std::get<core::Decimal>(result->value->data).text == "1e0");
    world.entities.front().overrides = {{{"stats", "count"}, Value(core::Decimal{"1250"})}};
    const auto invalid_input = fixture.definitions.Publish(fixture.SemanticBody(world), "2");
    assert(DefinitionRuntimeFactory::Create(fixture.definitions.catalog, invalid_input, fixture.Context(), &runtime) == RuntimeError::SUCCESS);
    const auto previous = result;
    assert(runtime->QueryCapability("counter.read", {10}, &result) == RuntimeError::ERR_WORLD_UNSUPPORTED_VALUE && result == previous);
    world.entities.front().overrides = {{{"stats", "count"}, Value(core::Decimal{"1100"})}};
    const auto invalid_output = fixture.definitions.Publish(fixture.SemanticBody(world), "3");
    assert(DefinitionRuntimeFactory::Create(fixture.definitions.catalog, invalid_output, fixture.Context(), &runtime) == RuntimeError::SUCCESS);
    assert(runtime->QueryCapability("counter.read", {10}, &result) == RuntimeError::ERR_WORLD_UNSUPPORTED_VALUE && result == previous);
}

void TestMappingBounds() {
    tests::CapabilityFixture fixture;
    auto mapping = fixture.Mapping("bounded");
    const auto reference = fixture.Publish(mapping);
    Value result("preserved");
    const std::vector<kernel::VersionRef> too_many(65, reference);
    assert(MapCapabilityValue(fixture.definitions.catalog.Snapshot(), too_many, Value(core::Decimal{"1"}), result) == kernel::DefinitionError::CAPACITY_EXCEEDED);
    assert(std::get<std::string>(result.data) == "preserved");
    const auto capability = fixture.Publish(fixture.Contract("bounded-capability"));
    CapabilityCompatibilityReport report;
    report.input_id = "preserved";
    assert(CheckCapabilityCompatibility(fixture.definitions.catalog.Snapshot(), capability, capability, too_many, Value{}, report) == kernel::DefinitionError::CAPACITY_EXCEEDED);
    assert(report.input_id == "preserved");
    assert(MapCapabilityValue(fixture.definitions.catalog.Snapshot(), {}, Value(Value::Object{}), result) == kernel::DefinitionError::INVALID_VALUE);
    assert(std::get<std::string>(result.data) == "preserved");
    mapping.scale = core::Decimal{"1e5000"};
    const auto oversized = fixture.Publish(mapping, "2");
    assert(MapCapabilityValue(fixture.definitions.catalog.Snapshot(), {oversized}, Value(core::Decimal{"1"}), result) == kernel::DefinitionError::CAPACITY_EXCEEDED);
    assert(std::get<std::string>(result.data) == "preserved");
    auto invalid = fixture.Contract("boolean-error");
    invalid.output.type = "boolean"; invalid.output.unit.clear(); invalid.output.minimum.reset(); invalid.output.maximum.reset();
    invalid.absolute_error = core::Decimal{"0.01"};
    kernel::CompiledDefinition compiled;
    assert(fixture.definitions.catalog.Compile(CapabilityContractBody(fixture.capability_schema, fixture.definitions.semantics, invalid), compiled) == kernel::DefinitionError::VALIDATION_FAILED);
}

int main(int argc, char** argv) {
    if (argc == 2 && std::string_view(argv[1]) == "--bounds") {
        TestMappingBounds();
        std::cout << "status=passed suite=capability_bounds scenarios=1\n";
        return 0;
    }
    if (argc == 3 && std::string_view(argv[1]) == "--cold-write") {
        tests::CapabilityFixture fixture;
        const auto offered = fixture.Publish(fixture.Contract("offered", "200"));
        const auto wanted = fixture.Publish(fixture.Contract("wanted", "100"));
        fixture.query = offered;
        const auto model = fixture.AddModel();
        const auto definition = fixture.definitions.Publish(fixture.SemanticBody(fixture.SemanticWorld(model, wanted, offered)));
        std::unique_ptr<DefinitionRuntimeSession> runtime;
        assert(DefinitionRuntimeFactory::Create(fixture.definitions.catalog, definition, fixture.Context(), &runtime) == RuntimeError::SUCCESS);
        std::vector<std::uint8_t> saved;
        assert(runtime->Save(saved) == RuntimeError::SUCCESS);
        std::ofstream file(argv[2], std::ios::binary);
        file.write(reinterpret_cast<const char*>(saved.data()), static_cast<std::streamsize>(saved.size()));
        file.close();
        assert(file.good());
        std::cout << "status=passed capability-cold=write\n";
        return 0;
    }
    if (argc == 3 && std::string_view(argv[1]) == "--cold-read") {
        tests::CapabilityFixture fixture;
        fixture.query = fixture.Publish(fixture.Contract("offered", "200"));
        fixture.AddModel();
        std::ifstream file(argv[2], std::ios::binary);
        assert(file.good());
        const std::vector<std::uint8_t> saved{std::istreambuf_iterator<char>(file), {}};
        assert(!file.bad());
        std::unique_ptr<DefinitionRuntimeSession> runtime;
        assert(DefinitionRuntimeFactory::Restore(saved, fixture.definitions.catalog, fixture.Context(), &runtime) == RuntimeError::SUCCESS);
        std::shared_ptr<const NativeCapabilityQueryResult> result;
        assert(runtime->QueryCapability("counter.read", {10}, &result) == RuntimeError::SUCCESS);
        assert(std::get<core::Decimal>(result->value->data).text == "3e0" && !result->check_id.empty());
        std::cout << "status=passed capability-cold=read value=3\n";
        return 0;
    }
    if (argc != 1) return 2;
    TestDirectionalDomainsAndSemanticIdentity();
    TestMappingsPrecisionAndErrorPropagation();
    TestContractCanonicalizationAndAtomicPublication();
    TestNativeCompilationQueryAndRestore();
    TestNativeMappedQueryAndInputGuard();
    TestMappingBounds();
    std::cout << "status=passed suite=capability_contract scenarios=6\n";
}
