#include "../support/class_operation_fixtures.hpp"
#include <worldloom/package/world_package_general_runtime.hpp>
#include <fstream>
#include <iostream>

using namespace worldloom;
using namespace worldloom::package;

void TestOperationInheritanceAndIdentity() {
    tests::OperationFixture fixture;
    auto parent_contract = tests::CounterOperation("15", "15");
    const auto parent = fixture.definitions.Publish(fixture.ClassBody("parent", {parent_contract}));
    auto trait_contract = tests::CounterOperation("10", "12");
    trait_contract.eligibility.front().minimum = core::Decimal{"5"};
    const auto trait = fixture.definitions.Publish(fixture.ClassBody("trait", {trait_contract}));
    const std::vector<kernel::DefinitionDependency> parents{{"parent", parent.Record()->reference}, {"trait", trait.Record()->reference}};
    const auto child_body = narrative::ClassOperationBody(fixture.operation_schema, fixture.definitions.semantics,
        {"test", "definition", "child"}, {}, {}, {}, parents);
    const auto child = fixture.definitions.Publish(child_body);
    std::vector<narrative::ClassOperationContract> operations;
    assert(narrative::class_operation_detail::ParseOperations(*core::Member(child.Record()->body.content, "effective_operations"), operations));
    assert(operations.size() == 1);
    assert(operations.front().eligibility.front().minimum->text == "5e0");
    assert(operations.front().eligibility.front().maximum->text == "1e1");
    assert(operations.front().outcomes.front().maximum->text == "12e0");
    assert(operations.front().eligibility.front().sources.size() == 2);
    assert(operations.front().eligibility.front().sources[0] == parent.Record()->reference);
    assert(operations.front().eligibility.front().sources[1] == trait.Record()->reference);

    auto equivalent = fixture.ClassBody("parent", {parent_contract});
    auto canonical = parent_contract;
    canonical.eligibility.front().maximum = core::Decimal{"15.00"};
    kernel::CompiledDefinition first, second;
    assert(fixture.definitions.catalog.Compile(equivalent, first) == kernel::DefinitionError::NONE);
    assert(fixture.definitions.catalog.Compile(fixture.ClassBody("parent", {canonical}), second) == kernel::DefinitionError::NONE);
    assert(first.content_id == second.content_id);
    canonical.eligibility.front().maximum = core::Decimal{"14"};
    assert(fixture.definitions.catalog.Compile(fixture.ClassBody("parent", {canonical}), second) == kernel::DefinitionError::NONE);
    assert(first.content_id != second.content_id);

    auto conflict = trait_contract;
    conflict.eligibility.front().minimum = core::Decimal{"16"};
    conflict.eligibility.front().maximum = core::Decimal{"20"};
    const auto other = fixture.definitions.Publish(fixture.ClassBody("conflict", {conflict}));
    auto bad = narrative::ClassOperationBody(fixture.operation_schema, fixture.definitions.semantics,
        {"test", "definition", "bad"}, {}, {}, {}, {{"parent", parent.Record()->reference}, {"trait", other.Record()->reference}});
    kernel::DefinitionDiagnostic diagnostic;
    second.content_id = "preserved";
    assert(fixture.definitions.catalog.Compile(bad, second, &diagnostic) == kernel::DefinitionError::VALIDATION_FAILED);
    assert(second.content_id == "preserved");
    assert(diagnostic.location == "increment/actor/stats/count");
    assert(diagnostic.message.find(parent.Record()->reference.content_id) != std::string::npos);
    assert(diagnostic.message.find(other.Record()->reference.content_id) != std::string::npos);
    assert(diagnostic.message.find("16e0") != std::string::npos);

    auto missing = fixture.ClassBody("missing", {});
    assert(fixture.definitions.catalog.Compile(missing, second) == kernel::DefinitionError::VALIDATION_FAILED);
    conflict = parent_contract;
    conflict.eligibility.front().unit = "meters";
    assert(fixture.definitions.catalog.Compile(fixture.ClassBody("unit", {conflict}), second) == kernel::DefinitionError::VALIDATION_FAILED);
    auto wider = tests::CounterOperation("20", "20");
    const auto tightened = fixture.definitions.Publish(fixture.ClassBody("tightened", {wider}, {{"parent", parent.Record()->reference}}));
    operations.clear();
    assert(narrative::class_operation_detail::ParseOperations(*core::Member(tightened.Record()->body.content, "effective_operations"), operations));
    assert(operations.front().eligibility.front().maximum->text == "15e0");
}

void TestEffectScopeAliases() {
    tests::OperationFixture fixture;
    auto actor_scope = tests::CounterOperation();
    actor_scope.writes = {{"actor", "stats", "count"}};
    const auto parent = fixture.definitions.Publish(fixture.ClassBody("actor-scope", {actor_scope}));
    const auto trait = fixture.definitions.Publish(fixture.ClassBody("target-scope", {tests::CounterOperation()}));
    fixture.entity_class = fixture.definitions.Publish(narrative::ClassOperationBody(fixture.operation_schema, fixture.definitions.semantics,
        {"test", "definition", "combined-scope"}, {}, {}, {}, {{"parent", parent.Record()->reference}, {"trait", trait.Record()->reference}}));
    auto world = fixture.World(fixture.model);
    world.entities.push_back({20, parent.Record()->reference, {}});
    const auto definition = fixture.PublishWorld(world);
    std::unique_ptr<DefinitionRuntimeSession> runtime;
    assert(DefinitionRuntimeFactory::Create(fixture.definitions.catalog, definition, fixture.Context(), &runtime) == RuntimeError::SUCCESS);
    auto preview_context = fixture.Context({502, 1});
    std::unique_ptr<DefinitionRuntimeSession> preview;
    assert(worldloom::package::WorldPackagePreviewSessionFactory::CreateFromDefinition(fixture.definitions.catalog,
        definition, preview_context, &preview) == RuntimeError::SUCCESS);
    auto preview_request = fixture.Request();
    preview_request.address = preview_context.address;
    std::shared_ptr<const worldloom::kernel::ActionReceipt> preview_receipt;
    assert(preview->SubmitAction(preview_request, &preview_receipt) == RuntimeError::SUCCESS && tests::Count(*preview) == 5);
    preview_request.request_id = 2;
    preview_request.target = {20};
    assert(preview->SubmitAction(preview_request, &preview_receipt) == RuntimeError::ERR_WORLD_ACTION_INVALID);
    assert(preview->Definition().Record()->reference == runtime->Definition().Record()->reference);
    std::shared_ptr<const worldloom::kernel::ActionReceipt> receipt;
    auto request = fixture.Request();
    assert(runtime->SubmitAction(request, &receipt) == RuntimeError::SUCCESS && tests::Count(*runtime) == 5);
    const auto before = runtime->Checkpoint();
    request.request_id = 2; request.target = {20};
    assert(runtime->SubmitAction(request, &receipt) == RuntimeError::ERR_WORLD_ACTION_INVALID);
    assert(runtime->Checkpoint() == before);
}

void TestDynamicWriteScopes() {
    using namespace native_definition_detail;
    using Kind = kernel::PropertyValueKind;
    constexpr std::uint32_t sparse_id = 0xfffffff0u;
    const NativeFieldBinding count{{"stats", "count"}, 7, Kind::SIGNED_INTEGER};
    const NativeFieldBinding score{{"stats", "score"}, sparse_id, Kind::SIGNED_INTEGER};
    NativeOperationChecks checks;
    checks.class_tag_field_id = 1;
    checks.fields.emplace(count.key, count);
    checks.fields.emplace(score.key, score);
    auto& operation = checks.spawnable_classes["dynamic"].operations[37];
    operation.behavior.id = "update";
    const narrative::ClassOperationField actor{"actor", "stats", "count"}, target{"target", "stats", "count"};
    const narrative::ClassOperationField anyone{"any", "stats", "score"}, missing{"any", "stats", "unbound"};
    const auto bind = [&](std::vector<std::vector<narrative::ClassOperationField>> scopes) {
        operation.contract.write_scopes = std::move(scopes);
        operation.writes.emplace(operation.contract, checks.fields);
    };

    kernel::ActionSnapshot before;
    before.request.actor = {10};
    before.request.target = {20};
    before.request.rule_id = 37;
    for (std::uint64_t id : {10u, 20u, 30u}) {
        auto& entity = before.entities[{id}];
        entity.identity = {id};
        entity.fields.emplace(1, kernel::PropertyValue("dynamic"));
        entity.fields.emplace(7, kernel::PropertyValue(core::i64{1}));
        entity.fields.emplace(91, kernel::PropertyValue(0.0));
        entity.fields.emplace(sparse_id, kernel::PropertyValue(core::i64{2}));
    }
    kernel::WorldCheckpoint after;
    after.entities = before.entities;
    std::string error;
    const auto accepted = [&] { assert(checks.After(before, after, &error) == RuntimeError::SUCCESS); };
    const auto refused = [&](std::string_view reason) {
        assert(checks.After(before, after, &error) == RuntimeError::ERR_WORLD_ACTION_INVALID);
        assert(error.find(reason) != std::string::npos);
    };
    bind({{actor, target, anyone, missing}, {target, anyone, missing}});
    after.entities.at({20}).fields.at(7) = kernel::PropertyValue(core::i64{3});
    after.entities.at({30}).fields.at(sparse_id) = kernel::PropertyValue(core::i64{4});
    accepted();
    after.entities.at({30}).fields.at(91) = kernel::PropertyValue(-0.0);
    refused("outside its effect scope");
    after.entities = before.entities;
    after.entities.at({10}).fields.at(7) = kernel::PropertyValue(core::i64{3});
    refused("outside its effect scope");
    bind({{actor}, {target}});
    refused("outside its effect scope");
    before.request.target = before.request.actor;
    accepted();
    bind({{actor}, {}, {actor}});
    refused("outside its effect scope");
    bind({});
    refused("outside its effect scope");
    after.entities = before.entities;
    accepted();
    after.entities.at({10}).fields.erase(91);
    refused("changes the declared field set");

    // A spawn between old IDs must not consume the next existing entity during the ordered comparison.
    operation.contract.spawns = true;
    narrative::ClassField tag;
    tag.component = "meta"; tag.id = "tag"; tag.type = "string";
    checks.spawnable_contracts["new"] = {{{{"meta", "tag"}, 1, Kind::TEXT}, tag}};
    after.entities = before.entities;
    auto& spawned = after.entities[{15}];
    spawned.identity = {15};
    spawned.fields.emplace(1, kernel::PropertyValue("new"));
    accepted();
    after.entities.at({20}).fields.at(7) = kernel::PropertyValue(core::i64{3});
    refused("outside its effect scope");
    after.entities.erase({20});
    refused("changes the declared entity set");
}

void TestEligibilityRetryAndAdvance() {
    tests::OperationFixture fixture;
    const auto definition = fixture.Define(tests::CounterOperation("3"));
    std::unique_ptr<DefinitionRuntimeSession> runtime;
    assert(DefinitionRuntimeFactory::Create(fixture.definitions.catalog, definition, fixture.Context(), &runtime) == RuntimeError::SUCCESS);
    auto request = fixture.Request();
    std::shared_ptr<const worldloom::kernel::ActionReceipt> receipt;
    assert(runtime->SubmitAction(request, &receipt) == RuntimeError::SUCCESS);
    assert(tests::Count(*runtime) == 5);
    const auto before = runtime->Checkpoint();
    const auto original = *receipt;
    assert(runtime->SubmitAction(request, &receipt) == RuntimeError::SUCCESS && *receipt == original);
    assert(runtime->Checkpoint() == before);
    request.request_id = 2;
    auto* old = receipt.get();
    std::string error;
    assert(runtime->SubmitAction(request, &receipt, &error) == RuntimeError::ERR_WORLD_ACTION_INVALID);
    assert(error.find("increment/actor/stats/count") != std::string::npos);
    assert(runtime->Checkpoint() == before && receipt.get() == old);
    assert(runtime->AdvanceModel(fixture.model, 1, 1) == RuntimeError::ERR_WORLD_ACTION_INVALID);
    assert(runtime->Checkpoint() == before);

    std::unique_ptr<DefinitionRuntimeSession> fresh;
    assert(DefinitionRuntimeFactory::Create(fixture.definitions.catalog, definition, fixture.Context(), &fresh) == RuntimeError::SUCCESS);
    const auto initial = fresh->Checkpoint();
    assert(fresh->AdvanceModel(fixture.model, 2, 2) == RuntimeError::ERR_WORLD_ACTION_INVALID);
    assert(fresh->Checkpoint() == initial);
    assert(fresh->AdvanceModel(fixture.model, 1, 1) == RuntimeError::SUCCESS);
    assert(tests::Count(*fresh) == 5);

    std::vector<std::uint8_t> saved;
    assert(runtime->Save(saved) == RuntimeError::SUCCESS);
    tests::OperationFixture installed;
    std::unique_ptr<DefinitionRuntimeSession> restored;
    assert(DefinitionRuntimeFactory::Restore(saved, installed.definitions.catalog, installed.Context(), &restored) == RuntimeError::SUCCESS);
    assert(restored->Checkpoint() == before);
    request.request_id = 1;
    assert(restored->SubmitAction(request, &receipt) == RuntimeError::SUCCESS && *receipt == original);
    request.request_id = 3;
    assert(restored->SubmitAction(request, &receipt) == RuntimeError::ERR_WORLD_ACTION_INVALID);
    assert(restored->Checkpoint() == before);
}

void TestOutcomeAndScopeRollback() {
    for (const bool scope : {false, true}) {
        tests::OperationFixture fixture;
        auto operation = tests::CounterOperation("20", scope ? "20" : "4");
        if (scope) operation.writes.clear();
        const auto definition = fixture.Define(operation);
        std::unique_ptr<DefinitionRuntimeSession> runtime;
        assert(DefinitionRuntimeFactory::Create(fixture.definitions.catalog, definition, fixture.Context(), &runtime) == RuntimeError::SUCCESS);
        const auto before = runtime->Checkpoint();
        auto receipt = std::make_shared<const worldloom::kernel::ActionReceipt>();
        auto* old = receipt.get();
        std::string error;
        assert(runtime->SubmitAction(fixture.Request(), &receipt, &error) == RuntimeError::ERR_WORLD_ACTION_INVALID);
        assert(error.find(scope ? "effect scope" : "increment/target/stats/count") != std::string::npos);
        assert(runtime->Checkpoint() == before && receipt.get() == old);
        assert(runtime->AdvanceModel(fixture.model, 1, 1) == RuntimeError::ERR_WORLD_ACTION_INVALID);
        assert(runtime->Checkpoint() == before);
    }
}

void TestTypedParametersAndComposition() {
    tests::OperationFixture fixture;
    auto operation = tests::CounterOperation();
    auto parameter = tests::CountConstraint("parameter", "1", "4");
    parameter.field.component.clear();
    parameter.field.id = "amount";
    operation.eligibility.push_back(parameter);
    const auto definition = fixture.Define(operation);
    std::unique_ptr<DefinitionRuntimeSession> runtime;
    assert(DefinitionRuntimeFactory::Create(fixture.definitions.catalog, definition, fixture.Context(), &runtime) == RuntimeError::SUCCESS);
    auto request = fixture.Request();
    auto receipt = std::make_shared<const worldloom::kernel::ActionReceipt>();
    const auto before = runtime->Checkpoint();
    assert(runtime->SubmitAction(request, &receipt) == RuntimeError::ERR_WORLD_ACTION_INVALID);
    const std::vector<Value> invalid{
        Value(Value::Object{{"amount", Value("2")}}),
        Value(Value::Object{{"amount", Value(core::Decimal{"5"})}}),
        Value(Value::Object{{"amount", Value(core::Decimal{"2"})}, {"extra", Value(true)}})};
    for (const auto& value : invalid) {
        assert(narrative::EncodeOperationParameters(value, request.parameters) == core::ValueError::NONE);
        assert(runtime->SubmitAction(request, &receipt) == RuntimeError::ERR_WORLD_ACTION_INVALID);
        assert(runtime->Checkpoint() == before);
    }
    request.parameters = "broken";
    assert(runtime->SubmitAction(request, &receipt) == RuntimeError::ERR_WORLD_ACTION_INVALID);
    assert(runtime->Checkpoint() == before);
    assert(narrative::EncodeOperationParameters(Value(Value::Object{{"amount", Value(core::Decimal{"2"})}}), request.parameters) == core::ValueError::NONE);
    assert(runtime->SubmitAction(request, &receipt) == RuntimeError::SUCCESS && tests::Count(*runtime) == 5);
    std::vector<std::uint8_t> saved;
    assert(runtime->Save(saved) == RuntimeError::SUCCESS);
    std::unique_ptr<DefinitionRuntimeSession> restored;
    assert(DefinitionRuntimeFactory::Restore(saved, fixture.definitions.catalog, fixture.Context(), &restored) == RuntimeError::SUCCESS);
    const auto checkpoint = runtime->Checkpoint();
    assert(restored->Checkpoint() == checkpoint);
    assert(restored->SubmitAction(request, &receipt) == RuntimeError::SUCCESS && restored->Checkpoint() == checkpoint);
    auto incompatible = operation;
    incompatible.outcomes.front().unit = "seconds";
    kernel::CompiledDefinition compiled;
    const auto bad_class = fixture.definitions.Publish(fixture.ClassBody("wrong-target-unit", {incompatible}));
    auto world = fixture.World(fixture.model);
    world.entities.front().class_definition = bad_class.Record()->reference;
    assert(fixture.definitions.catalog.Compile(fixture.Body(world), compiled) == kernel::DefinitionError::VALIDATION_FAILED);
}

void TestUndeclaredActorRule() {
    tests::OperationFixture fixture;
    auto body = narrative::ClassOperationBody(fixture.operation_schema, fixture.definitions.semantics,
        {"test", "definition", "passive"}, {fixture.field}, {}, {});
    fixture.entity_class = fixture.definitions.Publish(body);
    const auto definition = fixture.PublishWorld(fixture.World(fixture.model));
    std::unique_ptr<DefinitionRuntimeSession> runtime;
    assert(DefinitionRuntimeFactory::Create(fixture.definitions.catalog, definition, fixture.Context(), &runtime) == RuntimeError::SUCCESS);
    const auto before = runtime->Checkpoint();
    std::shared_ptr<const worldloom::kernel::ActionReceipt> receipt;
    assert(runtime->SubmitAction(fixture.Request(), &receipt) == RuntimeError::ERR_WORLD_ACTION_INVALID);
    assert(runtime->AdvanceModel(fixture.model, 1, 1) == RuntimeError::ERR_WORLD_ACTION_INVALID);
    assert(runtime->Checkpoint() == before);
}

void TestReactionBoundary() {
    tests::OperationFixture fixture;
    const auto definition = fixture.Define(tests::CounterOperation("20", "3"));
    auto provider = std::make_shared<NativeModelProvider>(*fixture.providers.front());
    const auto instantiate = provider->instantiate;
    provider->instantiate = [instantiate](const auto& parameters, const auto& fields, auto& output, auto* error) {
        const auto code = instantiate(parameters, fields, output, error);
        if (code != RuntimeError::SUCCESS) return code;
        const auto source = output.contract.rule_sources.at(37);
        output.bind = [source](worldloom::kernel::WorldRuntime& runtime, std::string*) {
            worldloom::kernel::RuleDefinition rule;
            rule.source = source;
            rule.evaluator = [](const auto&) { worldloom::kernel::ActionEvaluation result; result.state = worldloom::kernel::ActionState::COMPLETED; return result; };
            rule.reactions.push_back([](const worldloom::kernel::ActionSnapshot& snapshot) {
                worldloom::kernel::ActionEvaluation result;
                result.state = worldloom::kernel::ActionState::COMPLETED;
                if (std::get<worldloom::core::i64>(snapshot.ReadField({10}, 7)->StorageValue()) == 3)
                    result.mutations.push_back({{10}, 7, worldloom::kernel::MutationOp::ADD, worldloom::kernel::PropertyValue(worldloom::core::i64{1})});
                return result;
            });
            return runtime.RegisterRuleSet(37, rule);
        };
        return RuntimeError::SUCCESS;
    };
    auto context = fixture.Context();
    context.providers = {provider};
    std::unique_ptr<DefinitionRuntimeSession> runtime;
    assert(DefinitionRuntimeFactory::Create(fixture.definitions.catalog, definition, context, &runtime) == RuntimeError::SUCCESS);
    const auto before = runtime->Checkpoint();
    std::shared_ptr<const worldloom::kernel::ActionReceipt> receipt;
    assert(runtime->SubmitAction(fixture.Request(), &receipt) == RuntimeError::ERR_WORLD_ACTION_INVALID);
    assert(runtime->Checkpoint() == before);
}

void TestLongActionRestorationAndCleanup() {
    tests::OperationFixture fixture;
    auto operation = tests::CounterOperation();
    operation.eligibility.front().minimum = core::Decimal{"3"};
    const auto definition = fixture.Define(operation);
    auto provider = std::make_shared<NativeModelProvider>(*fixture.providers.front());
    const auto instantiate = provider->instantiate;
    provider->instantiate = [instantiate](const auto& parameters, const auto& fields, auto& output, auto* error) {
        const auto code = instantiate(parameters, fields, output, error);
        if (code != RuntimeError::SUCCESS) return code;
        const auto source = output.contract.rule_sources.at(37);
        output.bind = [source](worldloom::kernel::WorldRuntime& runtime, std::string*) {
            return runtime.RegisterRule(37, [](const worldloom::kernel::ActionSnapshot& snapshot) {
                worldloom::kernel::ActionEvaluation result;
                result.state = snapshot.request.requested_state;
                if (snapshot.request.action_id == 0)
                    result.reservation_mutations.push_back({snapshot.request.target, 7, worldloom::kernel::MutationOp::ADD, worldloom::kernel::PropertyValue(worldloom::core::i64{-1})});
                return result;
            }, source);
        };
        return RuntimeError::SUCCESS;
    };
    auto context = fixture.Context();
    context.providers = {provider};
    std::unique_ptr<DefinitionRuntimeSession> runtime;
    assert(DefinitionRuntimeFactory::Create(fixture.definitions.catalog, definition, context, &runtime) == RuntimeError::SUCCESS);
    auto request = fixture.Request();
    request.requested_state = worldloom::kernel::ActionState::RUNNING;
    std::shared_ptr<const worldloom::kernel::ActionReceipt> receipt;
    assert(runtime->StartLongAction(request, &receipt) == RuntimeError::SUCCESS);
    assert(tests::Count(*runtime) == 2);
    const auto action = receipt->action_id;
    const auto before = runtime->Checkpoint();
    std::vector<std::uint8_t> saved;
    assert(runtime->Save(saved) == RuntimeError::SUCCESS);
    std::unique_ptr<DefinitionRuntimeSession> restored;
    assert(DefinitionRuntimeFactory::Restore(saved, fixture.definitions.catalog, context, &restored) == RuntimeError::SUCCESS);
    assert(restored->Checkpoint() == before);
    assert(restored->AdvanceLongAction(action, worldloom::kernel::ActionState::CANCELLED, {}, 2, &receipt) == RuntimeError::SUCCESS);
    assert(tests::Count(*restored) == 3 && restored->Checkpoint().active_actions.empty());
    const auto cancelled = restored->Checkpoint();
    const auto returned = *receipt;
    assert(restored->AdvanceLongAction(action, worldloom::kernel::ActionState::CANCELLED, {}, 2, &receipt) == RuntimeError::SUCCESS);
    assert(restored->Checkpoint() == cancelled && *receipt == returned);
}

void TestCheckFailuresAndCatalogBudget() {
    for (const bool after : {false, true}) {
        for (const bool allocation : {false, true}) {
            tests::OperationFixture fixture;
            const auto definition = fixture.Define(tests::CounterOperation());
            auto provider = std::make_shared<NativeModelProvider>(*fixture.providers.front());
            const auto instantiate = provider->instantiate;
            provider->instantiate = [instantiate, after, allocation](const auto& parameters, const auto& fields, auto& output, auto* error) {
                auto code = instantiate(parameters, fields, output, error);
                if (code != RuntimeError::SUCCESS) return code;
                const auto bind = output.bind;
                output.bind = [bind, after, allocation](worldloom::kernel::WorldRuntime& runtime, std::string* error) {
                    const auto code = bind(runtime, error);
                    if (code != RuntimeError::SUCCESS) return code;
                    const auto fail = [allocation]() -> RuntimeError {
                        if (allocation) throw std::bad_alloc();
                        throw std::runtime_error("constraint failure");
                    };
                    worldloom::kernel::RulePrecondition precondition;
                    worldloom::kernel::RulePostcondition postcondition;
                    if (after) postcondition = [fail](const auto&, const auto&, auto*) { return fail(); };
                    else precondition = [fail](const auto&, auto*) { return fail(); };
                    return runtime.AddRuleChecks(37, precondition, postcondition);
                };
                return RuntimeError::SUCCESS;
            };
            auto context = fixture.Context(); context.providers = {provider};
            std::unique_ptr<DefinitionRuntimeSession> runtime;
            assert(DefinitionRuntimeFactory::Create(fixture.definitions.catalog, definition, context, &runtime) == RuntimeError::SUCCESS);
            const auto before = runtime->Checkpoint();
            std::shared_ptr<const worldloom::kernel::ActionReceipt> receipt;
            assert(runtime->SubmitAction(fixture.Request(), &receipt) == (allocation ? RuntimeError::ERR_WORLD_ALLOCATION_FAILED : RuntimeError::ERR_WORLD_ACTION_INVALID));
            assert(runtime->Checkpoint() == before);
        }
    }
    worldloom::kernel::RelationOptions options;
    options.limits.source = {"operation-checks", 1, 1};
    worldloom::kernel::WorldRuntime initial({70, 1}, 1, 0, 1, 1, options);
    assert(initial.CreateEntity({1}, {}).Succeeded());
    worldloom::kernel::RuleDefinition rule;
    rule.source = {"operation", 1, 1};
    rule.evaluator = [](const auto&) { worldloom::kernel::ActionEvaluation result; result.state = worldloom::kernel::ActionState::COMPLETED; return result; };
    rule.preconditions.push_back([](const auto&, auto*) { return RuntimeError::SUCCESS; });
    rule.postconditions.push_back([](const auto&, const auto&, auto*) { return RuntimeError::SUCCESS; });
    worldloom::kernel::WorldRuntimeCatalogInstallation installation;
    installation.installation.address = initial.GetAddress();
    installation.installation.time_domain = initial.GetTimeDomain();
    installation.installation.definition_version = initial.GetDefinitionVersion();
    installation.installation.time_domain_version = initial.GetTimeDomainVersion();
    installation.installation.profile = initial.GetProfile();
    installation.installation.relations = options;
    installation.installation.rules.emplace(37, rule);
    installation.limits.max_callbacks = 2;
    std::unique_ptr<worldloom::kernel::WorldRuntime> restored;
    assert(worldloom::kernel::WorldRuntime::CreateFromCheckpointWithCatalog(initial.ExportCheckpoint(), installation, &restored) == RuntimeError::ERR_WORLD_MIGRATION_CAPACITY_EXCEEDED);
    installation.limits.max_callbacks = 3;
    assert(worldloom::kernel::WorldRuntime::CreateFromCheckpointWithCatalog(initial.ExportCheckpoint(), installation, &restored) == RuntimeError::SUCCESS);
    worldloom::kernel::WorldMigrationCapture captured;
    assert(restored->CaptureMigrationBoundary(&captured) == RuntimeError::SUCCESS);
    assert(captured.DefaultRule(37)->precondition_count == 1 && captured.DefaultRule(37)->postcondition_count == 1);
}

int main(int argc, char** argv) {
    if (argc == 3 && std::string_view(argv[1]) == "--cold-write") {
        tests::OperationFixture fixture;
        const auto definition = fixture.Define(tests::CounterOperation("3"));
        std::unique_ptr<DefinitionRuntimeSession> runtime;
        assert(DefinitionRuntimeFactory::Create(fixture.definitions.catalog, definition, fixture.Context(), &runtime) == RuntimeError::SUCCESS);
        std::shared_ptr<const worldloom::kernel::ActionReceipt> receipt;
        assert(runtime->SubmitAction(fixture.Request(), &receipt) == RuntimeError::SUCCESS);
        std::vector<std::uint8_t> bytes;
        assert(runtime->Save(bytes) == RuntimeError::SUCCESS);
        std::ofstream file(argv[2], std::ios::binary);
        file.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
        file.close();
        assert(file.good());
        std::cout << "status=passed cold-process=write count=" << tests::Count(*runtime) << '\n';
        return 0;
    }
    if (argc == 3 && std::string_view(argv[1]) == "--cold-read") {
        std::ifstream file(argv[2], std::ios::binary);
        assert(file.good());
        const std::vector<std::uint8_t> bytes{std::istreambuf_iterator<char>(file), {}};
        assert(!file.bad());
        tests::OperationFixture installed;
        std::unique_ptr<DefinitionRuntimeSession> runtime;
        assert(DefinitionRuntimeFactory::Restore(bytes, installed.definitions.catalog, installed.Context(), &runtime) == RuntimeError::SUCCESS);
        assert(tests::Count(*runtime) == 5);
        const auto checkpoint = runtime->Checkpoint();
        std::shared_ptr<const worldloom::kernel::ActionReceipt> receipt;
        assert(runtime->SubmitAction(installed.Request(), &receipt) == RuntimeError::SUCCESS);
        assert(runtime->SubmitAction(installed.Request(2), &receipt) == RuntimeError::ERR_WORLD_ACTION_INVALID);
        assert(runtime->Checkpoint() == checkpoint);
        std::cout << "status=passed cold-process=read count=5 repeated=preserved eligibility=rejected\n";
        return 0;
    }
    if (argc != 1) return 2;
    TestOperationInheritanceAndIdentity();
    TestEffectScopeAliases();
    TestDynamicWriteScopes();
    TestEligibilityRetryAndAdvance();
    TestOutcomeAndScopeRollback();
    TestTypedParametersAndComposition();
    TestUndeclaredActorRule();
    TestReactionBoundary();
    TestLongActionRestorationAndCleanup();
    TestCheckFailuresAndCatalogBudget();
    std::cout << "status=passed suite=class_operations scenarios=10\n";
}
