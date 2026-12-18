#include "../support/definition_runtime_fixtures.hpp"
#include <worldloom/package/world_package_general_runtime.hpp>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>

using namespace worldloom;
using namespace worldloom::package;

void TestDefinitionToRuntimeAndRestore() {
    tests::RuntimeFixture fixture;
    const auto model = fixture.AddModel();
    const auto definition = fixture.PublishWorld(fixture.World(model));
    auto context = fixture.Context();
    std::unique_ptr<DefinitionRuntimeSession> runtime;
    std::string error;
    assert(worldloom::package::WorldPackageGeneralRuntimeFactory::CreateFromDefinition(fixture.definitions.catalog, definition, context, &runtime, &error) == RuntimeError::SUCCESS);
    assert(tests::Count(*runtime) == 3);
    worldloom::kernel::ActionRequest request;
    request.address = context.address; request.actor = {10}; request.target = {10}; request.rule_id = 37; request.request_id = 1;
    std::shared_ptr<const worldloom::kernel::ActionReceipt> receipt;
    assert(runtime->SubmitAction(request, &receipt, &error) == RuntimeError::SUCCESS);
    assert(receipt->Succeeded() && tests::Count(*runtime) == 5);
    const auto original_receipt = *receipt;
    assert(runtime->SubmitAction(request, &receipt, &error) == RuntimeError::SUCCESS);
    assert(*receipt == original_receipt && tests::Count(*runtime) == 5);
    assert(runtime->AdvanceModel(model, 2, 2, &error) == RuntimeError::SUCCESS);
    assert(tests::Count(*runtime) == 9);
    std::shared_ptr<const worldloom::package::WorldModelQueryResult> query;
    assert(runtime->Query(model, {10}, "counter.value", &query, &error) == RuntimeError::SUCCESS);
    assert(std::get<worldloom::core::i64>(query->value->StorageValue()) == 9);
    std::vector<std::uint8_t> bytes;
    assert(runtime->Save(bytes, &error) == RuntimeError::SUCCESS);
    const auto directory = std::filesystem::current_path() / ("native-world-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    assert(std::filesystem::create_directory(directory));
    const auto file_path = directory / "world.bin";
    { std::ofstream file(file_path, std::ios::binary); file.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size())); assert(file.good()); }
    std::vector<std::uint8_t> saved;
    { std::ifstream file(file_path, std::ios::binary); saved.assign(std::istreambuf_iterator<char>(file), {}); assert(!file.bad()); }
    const auto v2 = fixture.AddModel(2);
    const auto second_definition = fixture.PublishWorld(fixture.World(v2), "2");
    const auto directory_revision = fixture.definitions.catalog.Snapshot().Revision();
    context = fixture.Context();
    std::reverse(context.providers.begin(), context.providers.end());
    kernel::DefinitionCatalog installed;
    for (const auto& schema : {fixture.definitions.schema, fixture.world_schema, fixture.parameters}) {
        const auto entry = fixture.definitions.catalog.Snapshot().Lookup(schema);
        assert(entry && entry->normalize);
        assert(installed.RegisterArtifact(schema, entry->bytes, installed.Snapshot().Revision(), entry->normalize) == kernel::DefinitionError::NONE);
    }
    const auto installed_revision = installed.Snapshot().Revision();
    assert(!installed.Acquire(definition.Record()->reference).Record());
    std::unique_ptr<DefinitionRuntimeSession> restored;
    assert(worldloom::package::WorldPackageGeneralRuntimeFactory::RestoreFromDefinition(saved, installed, context, &restored, &error) == RuntimeError::SUCCESS);
    assert(restored->Checkpoint() == runtime->Checkpoint());
    assert(installed.Snapshot().Revision() == installed_revision);
    assert(!installed.Acquire(definition.Record()->reference).Record());
    request.request_id = 2;
    assert(restored->SubmitAction(request, &receipt, &error) == RuntimeError::SUCCESS);
    assert(tests::Count(*restored) == 11);
    assert(fixture.definitions.catalog.Snapshot().Revision() == directory_revision);
    std::unique_ptr<DefinitionRuntimeSession> second;
    assert(DefinitionRuntimeFactory::Create(fixture.definitions.catalog, second_definition, context, &second, &error) == RuntimeError::SUCCESS);
    request.request_id = 3;
    assert(second->SubmitAction(request, &receipt, &error) == RuntimeError::SUCCESS && tests::Count(*second) == 7);
    auto wrong_context = context;
    wrong_context.providers.erase(wrong_context.providers.begin() + 1);
    auto* prior = restored.get();
    const auto checkpoint = restored->Checkpoint();
    assert(DefinitionRuntimeFactory::Restore(saved, fixture.definitions.catalog, wrong_context, &restored, &error) != RuntimeError::SUCCESS);
    assert(restored.get() == prior && restored->Checkpoint() == checkpoint);
    assert(std::filesystem::remove(file_path));
    assert(std::filesystem::remove(directory));
}

void TestCompileContracts() {
    tests::RuntimeFixture fixture;
    const auto model = fixture.AddModel();
    auto world = fixture.World(model, "0");
    kernel::CompiledDefinition compiled;
    compiled.content_id = "preserved";
    assert(fixture.definitions.catalog.Compile(fixture.Body(world), compiled) == kernel::DefinitionError::VALIDATION_FAILED);
    assert(compiled.content_id == "preserved");
    world = fixture.World(model);
    world.requirements[0].capability = fixture.parameters;
    assert(fixture.definitions.catalog.Compile(fixture.Body(world), compiled) == kernel::DefinitionError::VALIDATION_FAILED);
    world = fixture.World(model);
    world.fields[0].kind = worldloom::kernel::PropertyValueKind::REAL;
    assert(fixture.definitions.catalog.Compile(fixture.Body(world), compiled) == kernel::DefinitionError::VALIDATION_FAILED);
    world = fixture.World(model);
    world.entities[0].overrides = {{{"stats", "count"}, core::Value(core::Decimal{"21"})}};
    assert(fixture.definitions.catalog.Compile(fixture.Body(world), compiled) == kernel::DefinitionError::VALIDATION_FAILED);
    world.entities[0].overrides[0].value = core::Value(core::Decimal{"20"});
    assert(fixture.definitions.catalog.Compile(fixture.Body(world), compiled) == kernel::DefinitionError::NONE);
    auto missing = fixture.Body(world);
    missing.dependencies.pop_back();
    assert(fixture.definitions.catalog.Compile(missing, compiled) == kernel::DefinitionError::MISSING_DEPENDENCY);
}

void TestStateGuardsAndPreview() {
    tests::RuntimeFixture fixture;
    const auto model = fixture.AddModel();
    const auto definition = fixture.PublishWorld(fixture.World(model, "10"));
    auto context = fixture.Context();
    std::unique_ptr<DefinitionRuntimeSession> runtime;
    assert(DefinitionRuntimeFactory::Create(fixture.definitions.catalog, definition, context, &runtime) == RuntimeError::SUCCESS);
    auto preview_context = fixture.Context({502, 1});
    std::unique_ptr<DefinitionRuntimeSession> preview;
    assert(worldloom::package::WorldPackagePreviewSessionFactory::CreateFromDefinition(fixture.definitions.catalog, definition, preview_context, &preview) == RuntimeError::SUCCESS);
    worldloom::kernel::ActionRequest request;
    request.address = context.address; request.actor = {10}; request.target = {10}; request.rule_id = 37;
    std::shared_ptr<const worldloom::kernel::ActionReceipt> receipt;
    assert(runtime->SubmitAction(request, &receipt) == RuntimeError::SUCCESS && tests::Count(*runtime) == 13);
    const auto checkpoint = runtime->Checkpoint();
    const auto* previous_receipt = receipt.get();
    assert(runtime->SubmitAction(request, &receipt) == RuntimeError::ERR_WORLD_UNSUPPORTED_VALUE);
    assert(runtime->Checkpoint() == checkpoint && receipt.get() == previous_receipt);
    assert(runtime->AdvanceModel(model, 1, 1) == RuntimeError::ERR_WORLD_UNSUPPORTED_VALUE);
    assert(runtime->Checkpoint() == checkpoint && tests::Count(*preview) == 3);
    auto denied = context;
    denied.adoption.authorize = [](const auto&, const auto&, auto, auto*) { return RuntimeError::ERR_WORLD_DEFINITION_INVALID; };
    auto* previous = runtime.get();
    assert(DefinitionRuntimeFactory::Create(fixture.definitions.catalog, definition, denied, &runtime) != RuntimeError::SUCCESS);
    assert(runtime.get() == previous && runtime->Checkpoint() == checkpoint);
    request.rule_id = native_definition_detail::kDefinitionRule;
    assert(runtime->SubmitAction(request, &receipt) != RuntimeError::SUCCESS && runtime->Checkpoint() == checkpoint);
}

void TestDefinitionBindingAndFailures() {
    tests::RuntimeFixture fixture;
    const auto model = fixture.AddModel();
    const auto first = fixture.PublishWorld(fixture.World(model, "1"));
    const auto second = fixture.PublishWorld(fixture.World(model, "2"), "2");
    auto context = fixture.Context();
    std::unique_ptr<DefinitionRuntimeSession> runtime;
    assert(DefinitionRuntimeFactory::Create(fixture.definitions.catalog, fixture.definitions.catalog.Acquire(first.Record()->reference), context, &runtime) == RuntimeError::SUCCESS);
    std::vector<std::uint8_t> saved;
    assert(runtime->Save(saved) == RuntimeError::SUCCESS);
    core::Value bundle;
    core::ValueLimits limits;
    limits.max_bytes = 64 * 1024 * 1024; limits.max_string_bytes = limits.max_bytes;
    assert(core::DecodeValue(saved, bundle, limits) == core::ValueError::NONE);
    for (auto& item : std::get<core::Value::Object>(bundle.data)) {
        if (item.first == "definition") item.second = kernel::definition_detail::ToValue(second.Record()->reference);
    }
    std::vector<std::uint8_t> wrong;
    assert(core::EncodeValue(bundle, wrong, limits) == core::ValueError::NONE);
    auto* prior = runtime.get();
    const auto checkpoint = runtime->Checkpoint();
    std::string error;
    assert(DefinitionRuntimeFactory::Restore(wrong, fixture.definitions.catalog, context, &runtime, &error) == RuntimeError::ERR_WORLD_CHECKPOINT_VERSION);
    assert(runtime.get() == prior && runtime->Checkpoint() == checkpoint);
    auto bad_provider = std::make_shared<NativeModelProvider>(*fixture.providers[0]);
    const auto instantiate = bad_provider->instantiate;
    bad_provider->instantiate = [instantiate](const auto& parameters, const auto& fields, auto& output, auto* error) {
        const auto result = instantiate(parameters, fields, output, error);
        output.contract.implementation_fingerprint = 999;
        return result;
    };
    context.providers = {bad_provider};
    assert(DefinitionRuntimeFactory::Create(fixture.definitions.catalog, first, context, &runtime) != RuntimeError::SUCCESS);
    assert(runtime.get() == prior && runtime->Checkpoint() == checkpoint);
    context.providers = fixture.providers;
    auto throwing = std::make_shared<NativeModelProvider>(*fixture.providers[0]);
    throwing->instantiate = [](const auto&, const auto&, auto&, auto*) -> RuntimeError { throw std::runtime_error("provider failed"); };
    context.providers = {throwing};
    assert(DefinitionRuntimeFactory::Create(fixture.definitions.catalog, first, context, &runtime) != RuntimeError::SUCCESS);
    assert(runtime.get() == prior);
}

void TestNativeValueRepresentation() {
    using Kind = worldloom::kernel::PropertyValueKind;
    worldloom::kernel::PropertyValue output(worldloom::core::i64{7});
    assert(native_definition_detail::NativeValue(core::Value(core::Decimal{"9007199254740993"}), Kind::SIGNED_INTEGER, output));
    assert(std::get<worldloom::core::i64>(output.StorageValue()) == 9007199254740993LL);
    assert(native_definition_detail::NativeValue(core::Value(core::Decimal{"18446744073709551615"}), Kind::UNSIGNED_INTEGER, output));
    assert(std::get<worldloom::core::u64>(output.StorageValue()) == (std::numeric_limits<worldloom::core::u64>::max)());
    const auto original = output;
    assert(!native_definition_detail::NativeValue(core::Value(core::Decimal{"18446744073709551616"}), Kind::UNSIGNED_INTEGER, output));
    assert(output == original);
    assert(!native_definition_detail::NativeValue(core::Value(core::Decimal{"9007199254740993"}), Kind::REAL, output));
    assert(output == original);
    assert(native_definition_detail::NativeValue(core::Value(core::Decimal{"9.1"}), Kind::REAL, output));
    assert(native_definition_detail::CommonValue(output) == core::Value(core::Decimal{"91e-1"}));
    assert(native_definition_detail::CommonValue(worldloom::kernel::PropertyValue(worldloom::core::i64{10})) == core::Value(core::Decimal{"1e1"}));
    const auto real = output;
    const std::string invalid_text(1, static_cast<char>(0xff));
    assert(!native_definition_detail::NativeValue(core::Value(invalid_text), Kind::TEXT, output));
    assert(output == real);
    assert(std::holds_alternative<std::monostate>(native_definition_detail::CommonValue(worldloom::kernel::PropertyValue(invalid_text)).data));
    assert(native_definition_detail::NativeValue(core::Value("中文"), Kind::TEXT, output));
    assert(native_definition_detail::CommonValue(output) == core::Value("中文"));
}

void TestModelQueryConflict() {
    tests::RuntimeFixture fixture;
    const auto model = fixture.AddModel();
    auto other = std::make_shared<NativeModelProvider>(*fixture.providers.front());
    other->resource.id = "counter-other";
    other->descriptor.contract.key.id = "counter-other";
    other->descriptor.contract.queries[0].unit = "different-unit";
    other->descriptor.contract.rule_sources.clear();
    other->descriptor.contract.rule_sources.emplace(38, worldloom::kernel::RuleImplementationSource{"counter-other", 1, 1});
    other->descriptor.capabilities[0].rule_id = 38;
    kernel::VersionRef other_reference;
    assert(RegisterNativeModelArtifact(fixture.definitions.catalog, *other, fixture.definitions.catalog.Snapshot().Revision(), other_reference) == kernel::DefinitionError::NONE);
    auto world = fixture.World(model);
    world.models.push_back({other_reference, world.models.front().parameters});
    kernel::CompiledDefinition output;
    assert(fixture.definitions.catalog.Compile(fixture.Body(world), output) == kernel::DefinitionError::VALIDATION_FAILED);
}

void TestRuleFailureCategories() {
    tests::RuntimeFixture fixture;
    const auto model = fixture.AddModel();
    const auto definition = fixture.PublishWorld(fixture.World(model));
    for (const bool reaction : {false, true}) {
        for (const bool allocation : {false, true}) {
            auto provider = std::make_shared<NativeModelProvider>(*fixture.providers.front());
            const auto instantiate = provider->instantiate;
            provider->instantiate = [instantiate, reaction, allocation](const auto& parameters, const auto& fields, auto& output, auto* error) {
                const auto code = instantiate(parameters, fields, output, error);
                if (code != RuntimeError::SUCCESS) return code;
                const auto source = output.contract.rule_sources.at(37);
                output.bind = [source, reaction, allocation](worldloom::kernel::WorldRuntime& runtime, std::string*) {
                    const auto fail = [allocation](const worldloom::kernel::ActionSnapshot&) -> worldloom::kernel::ActionEvaluation {
                        if (allocation) throw std::bad_alloc();
                        throw std::runtime_error("rule provider failed");
                    };
                    worldloom::kernel::RuleDefinition rule;
                    rule.source = source;
                    if (reaction) {
                        rule.evaluator = [](const worldloom::kernel::ActionSnapshot&) {
                            worldloom::kernel::ActionEvaluation result;
                            result.state = worldloom::kernel::ActionState::COMPLETED;
                            return result;
                        };
                        rule.reactions.push_back(fail);
                    } else {
                        rule.evaluator = fail;
                    }
                    return runtime.RegisterRuleSet(37, std::move(rule));
                };
                return RuntimeError::SUCCESS;
            };
            auto context = fixture.Context();
            context.providers = {provider};
            std::unique_ptr<DefinitionRuntimeSession> runtime;
            assert(DefinitionRuntimeFactory::Create(fixture.definitions.catalog, definition, context, &runtime) == RuntimeError::SUCCESS);
            const auto before = runtime->Checkpoint();
            auto receipt = std::make_shared<const worldloom::kernel::ActionReceipt>();
            const auto* prior = receipt.get();
            worldloom::kernel::ActionRequest request;
            request.address = context.address; request.actor = {10}; request.target = {10}; request.rule_id = 37;
            const auto expected = allocation ? RuntimeError::ERR_WORLD_ALLOCATION_FAILED : RuntimeError::ERR_WORLD_ACTION_INVALID;
            assert(runtime->SubmitAction(request, &receipt) == expected);
            assert(runtime->Checkpoint() == before && receipt.get() == prior);
        }
    }
}

void TestClassBehaviorBindings() {
    tests::RuntimeFixture fixture;
    const auto model = fixture.AddModel();
    VersionRef schema;
    assert(narrative::InstallClassDefinitionSchema(fixture.definitions.catalog,
        {"test", "schema", "class-definition"}, fixture.definitions.catalog.Snapshot().Revision(), schema) == DefinitionError::NONE);
    auto field = tests::NumberField("3", "0", "20", "count");
    field.id = "count";
    field.type = "integer";
    narrative::ClassBehaviorBinding behavior{"increment", model, fixture.action, 37, {}};
    const auto body = narrative::ClassDefinitionBody(schema, fixture.definitions.semantics,
        {"test", "definition", "behavior-parent"}, {field}, {behavior});
    const auto parent = fixture.definitions.Publish(body);
    const auto child = fixture.definitions.Publish(narrative::ClassDefinitionBody(schema, fixture.definitions.semantics,
        {"test", "definition", "behavior-child"}, {}, {}, {{"parent", parent.Record()->reference}}));
    const auto* inherited = core::Member(child.Record()->body.content, "effective_behaviors");
    const auto& values = std::get<Value::Array>(inherited->data);
    VersionRef inherited_source;
    assert(values.size() == 1 && kernel::definition_detail::Parse(*core::Member(values.front(), "source"), inherited_source));
    assert(inherited_source == parent.Record()->reference);
    auto world = fixture.World(model);
    world.entities.front().class_definition = child.Record()->reference;
    const auto definition = fixture.PublishWorld(world);
    std::unique_ptr<DefinitionRuntimeSession> runtime;
    assert(DefinitionRuntimeFactory::Create(fixture.definitions.catalog, definition, fixture.Context(), &runtime) == RuntimeError::SUCCESS);
    worldloom::kernel::ActionRequest request;
    request.address = runtime->Snapshot().address;
    request.actor = {10}; request.target = {10}; request.rule_id = 37;
    std::shared_ptr<const worldloom::kernel::ActionReceipt> receipt;
    assert(runtime->SubmitAction(request, &receipt) == RuntimeError::SUCCESS && tests::Count(*runtime) == 5);
    std::vector<std::uint8_t> saved;
    assert(runtime->Save(saved) == RuntimeError::SUCCESS);
    tests::RuntimeFixture fresh;
    fresh.AddModel();
    VersionRef restored_schema;
    assert(narrative::InstallClassDefinitionSchema(fresh.definitions.catalog, schema.resource,
        fresh.definitions.catalog.Snapshot().Revision(), restored_schema) == DefinitionError::NONE);
    std::unique_ptr<DefinitionRuntimeSession> restored;
    assert(DefinitionRuntimeFactory::Restore(saved, fresh.definitions.catalog, fresh.Context(), &restored) == RuntimeError::SUCCESS);
    assert(restored->Checkpoint() == runtime->Checkpoint());

    auto conflict = behavior;
    conflict.capability = fixture.query;
    kernel::CompiledDefinition output;
    kernel::DefinitionDiagnostic diagnostic;
    const auto conflict_result = fixture.definitions.catalog.Compile(narrative::ClassDefinitionBody(schema, fixture.definitions.semantics,
        {"test", "definition", "bad-override"}, {}, {conflict}, {{"parent", parent.Record()->reference}}), output, &diagnostic);
    if (conflict_result != DefinitionError::VALIDATION_FAILED)
        std::cerr << "behavior conflict code=" << static_cast<int>(conflict_result) << " location=" << diagnostic.location << " message=" << diagnostic.message << '\n';
    assert(conflict_result == DefinitionError::VALIDATION_FAILED);
    const auto other = fixture.definitions.Publish(narrative::ClassDefinitionBody(schema, fixture.definitions.semantics,
        {"test", "definition", "conflicting-trait"}, {field}, {conflict}));
    assert(fixture.definitions.catalog.Compile(narrative::ClassDefinitionBody(schema, fixture.definitions.semantics,
        {"test", "definition", "bad-composition"}, {}, {},
        {{"parent", parent.Record()->reference}, {"trait", other.Record()->reference}}), output) == DefinitionError::VALIDATION_FAILED);
    world.entities.front().class_definition = other.Record()->reference;
    assert(fixture.definitions.catalog.Compile(fixture.Body(world), output) == DefinitionError::VALIDATION_FAILED);
    const auto next_model = fixture.AddModel(2);
    auto replacement = behavior;
    replacement.model = next_model;
    const auto updated = fixture.definitions.Publish(narrative::ClassDefinitionBody(schema, fixture.definitions.semantics,
        {"test", "definition", "behavior-updated"}, {}, {replacement}, {{"parent", parent.Record()->reference}}));
    auto updated_world = fixture.World(next_model);
    updated_world.entities.front().class_definition = updated.Record()->reference;
    const auto updated_definition = fixture.PublishWorld(updated_world, "2");
    assert(DefinitionRuntimeFactory::Create(fixture.definitions.catalog, updated_definition, fixture.Context(), &restored) == RuntimeError::SUCCESS);
    assert(restored->SubmitAction(request, &receipt) == RuntimeError::SUCCESS && tests::Count(*restored) == 7);
}

void TestBranchForkAndColdRestore() {
    tests::RuntimeFixture fixture;
    const auto model = fixture.AddModel();
    const auto definition = fixture.PublishWorld(fixture.World(model));
    auto context = fixture.Context();
    std::unique_ptr<DefinitionRuntimeSession> parent;
    std::string error;
    assert(DefinitionRuntimeFactory::Create(fixture.definitions.catalog, definition, context, &parent, &error) == RuntimeError::SUCCESS);

    worldloom::kernel::ActionRequest req;
    req.address = context.address; req.actor = {10}; req.target = {10}; req.rule_id = 37; req.request_id = 1;
    std::shared_ptr<const worldloom::kernel::ActionReceipt> receipt;
    assert(parent->SubmitAction(req, &receipt, &error) == RuntimeError::SUCCESS && tests::Count(*parent) == 5);
    const auto fork_cp = parent->Checkpoint();

    // Advance parent past fork point
    req.request_id = 2;
    assert(parent->SubmitAction(req, &receipt, &error) == RuntimeError::SUCCESS && tests::Count(*parent) == 7);

    // Fork branch on same world_id with distinct branch_id
    auto child_ctx = context;
    child_ctx.address.branch_id = context.address.branch_id + 1;
    std::unique_ptr<DefinitionRuntimeSession> branch;
    assert(parent->ForkBranch(child_ctx, &branch, &error) == RuntimeError::SUCCESS);
    assert(tests::Count(*branch) == 7 && branch->Checkpoint().branch.IsPresent() &&
           branch->Checkpoint().branch.Get()->forks.size() == 1u);

    // Mutate forked branch independently, save it, and cold-restore the forked branch
    req.address = child_ctx.address; req.request_id = 3;
    assert(branch->SubmitAction(req, &receipt, &error) == RuntimeError::SUCCESS && tests::Count(*branch) == 9);
    std::vector<std::uint8_t> saved_branch;
    assert(branch->Save(saved_branch, &error) == RuntimeError::SUCCESS);

    std::unique_ptr<DefinitionRuntimeSession> cold_branch;
    assert(DefinitionRuntimeFactory::Restore(saved_branch, fixture.definitions.catalog, child_ctx, &cold_branch, &error) == RuntimeError::SUCCESS);
    assert(cold_branch->Checkpoint() == branch->Checkpoint() && tests::Count(*cold_branch) == 9);

    // Roll back parent to earlier fork_cp via RestoreCheckpointChecked
    assert(parent->RestoreCheckpointChecked(fork_cp, &error) == RuntimeError::SUCCESS);
    assert(tests::Count(*parent) == 5 && parent->Checkpoint() == fork_cp);
}

int main() {
    TestDefinitionToRuntimeAndRestore();
    TestCompileContracts();
    TestStateGuardsAndPreview();
    TestDefinitionBindingAndFailures();
    TestNativeValueRepresentation();
    TestModelQueryConflict();
    TestRuleFailureCategories();
    TestClassBehaviorBindings();
    TestBranchForkAndColdRestore();
    std::cout << "status=passed suite=definition_runtime scenarios=9\n";
}
