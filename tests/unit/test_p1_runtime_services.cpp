#include <worldloom/driver/driver_abi.hpp>
#include <worldloom/driver/patch_compaction.hpp>
#include <worldloom/external/mcp_bridge_service.hpp>
#include <worldloom/kernel/branch_history_lifecycle_service.hpp>
#include <worldloom/kernel/m1_ode_solver.hpp>
#include <worldloom/kernel/query_reuse_retention_service.hpp>
#include <worldloom/kernel/world_persistence.hpp>
#include <worldloom/kernel/world_runtime.hpp>
#include <worldloom/narrative/actor_control_handoff_service.hpp>
#include <worldloom/package/agent_extension_service.hpp>
#include <worldloom/package/authoring_workbench_service.hpp>
#include <worldloom/package/evolution_and_solver_service.hpp>
#include <worldloom/sensory/subscription_delivery_service.hpp>

#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <filesystem>
#include <string>
#include <vector>

using namespace worldloom::core;
using namespace worldloom::driver;
using namespace worldloom::external;
using namespace worldloom::kernel;
using namespace worldloom::narrative;
using namespace worldloom::package;
using namespace worldloom::sensory;

namespace {

unsigned g_checks = 0;
unsigned g_failures = 0;

void Check(bool ok, const char* msg) {
    ++g_checks;
    if (!ok) {
        ++g_failures;
        std::fprintf(stderr, "FAILURE #%u: %s\n", g_failures, msg);
        std::fflush(stderr);
    }
}

void Require(bool ok, const char* msg) {
    Check(ok, msg);
    if (!ok) {
        std::fprintf(stderr, "ABORTING due to failed requirement: %s\n", msg);
        std::fflush(stderr);
        std::exit(1);
    }
}

std::filesystem::path MakeTempDir(std::string_view tag) {
    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    const std::filesystem::path p =
        std::filesystem::temp_directory_path() / ("wl_p1_" + std::string(tag) + "_" + std::to_string(stamp));
    std::error_code ec;
    std::filesystem::remove_all(p, ec);
    std::filesystem::create_directories(p, ec);
    return p;
}

void RemoveTempDir(const std::filesystem::path& p) {
    std::error_code ec;
    std::filesystem::remove_all(p, ec);
}

void GrantWbPerms(AuthorizationService& auth, const CommonPrincipalRef& user, const CommonResourceRef& proj) {
    const CommonScope wild{proj, std::nullopt, std::nullopt, std::nullopt, std::nullopt};
    for (const char* act : {
             "capability:list", "definition:compile", "definition:register", "definition:read",
             "draft:create", "draft:edit", "draft:read", "draft:validate",
             "world:preview", "world:publish", "world:create", "world:query", "world:action",
             "world:migrate", "world:checkpoint", "world:restore",
             "operation:deliver", "operation:read", "operation:recover",
             "extension:develop", "extension:build", "extension:test",
             "model:register", "model_task:request", "model_task:claim", "model_task:submit"}) {
        auth.GrantPermission(user, act, wild);
    }
}

Value MakeWbArgs(
    const CommonScope& scope,
    const CommonVersionRef& profile_ref,
    std::optional<std::string> bk,
    Value input
) {
    CommonRequestContext ctx;
    ctx.scope = scope;
    ctx.service_profile = profile_ref;
    ctx.purpose = "p1_integration_test";
    ctx.business_key = std::move(bk);
    return Value(Value::Object{
        {"contract_version", Value("1")},
        {"context", ctx.ToValue()},
        {"input", std::move(input)},
    });
}

void TestKernelServicesRuntimeAndOperators() {
    BranchAndAdoptionService bsvc;
    BranchContextState main_seed;
    main_seed.stable_branch_id = "main";
    main_seed.metadata_slot = 1;
    main_seed.source_branch_id = "main";
    main_seed.source_revision = 1;
    main_seed.t = 0;
    main_seed.c = 10;
    main_seed.definition_version = "V1";
    main_seed.x = 2;
    main_seed.resource_r = 10;
    bsvc.SeedSourceBranch(std::move(main_seed));
    Require(bsvc.GetBranchRuntime("main") != nullptr, "P1-Kernel: main branch backed by live WorldRuntime");
    Require(bsvc.StartBranchLongAction("main", "act-1", 1, 2, 0), "P1-Kernel: long action starts on WorldRuntime");
    bsvc.AdvanceBranchCounter("main", 1);
    const auto* main_rt = bsvc.GetBranchRuntime("main");
    Check(main_rt != nullptr && main_rt->GetWorldTime() == 1 && main_rt->GetRevision() >= 1,
          "P1-Kernel: WorldRuntime time and revision advance on step");

    CommonServiceError berr;
    const auto b1 = bsvc.CreateBranchFromBoundary(
        "main", "b1", 2, 1, "V1", "pol-1", true, true, true, true, &berr);
    Require(b1.has_value(), "P1-Kernel: CloneForBranch succeeds");
    const auto* b1_rt = bsvc.GetBranchRuntime("b1");
    Check(b1_rt != nullptr && b1_rt->GetAddress() != main_rt->GetAddress() && b1->resource_r == 8,
          "P1-Kernel: forked branch has distinct WorldAddress and inherited resource state");

    HistoryAndRecomputeService hsvc;
    const auto h_wlc1 = hsvc.GetEncodedCheckpoint(hsvc.Current().revision);
    Check(hsvc.GetWorldRuntime() != nullptr && h_wlc1.has_value() && h_wlc1->size() >= 4u,
          "P1-Kernel: HistoryAndRecomputeService produces real WLC1 checkpoint bytes");
    const auto rev_before_preview = hsvc.GetWorldRuntime()->GetRevision();
    const auto prev = hsvc.PreviewHistoricalAddition(5);
    Check(prev.preview_n == prev.source_n + 5 &&
              hsvc.GetWorldRuntime()->GetRevision() == rev_before_preview,
          "P1-Kernel: PreviewHistoricalAddition runs in isolated cloned runtime without mutating live revision");

    EntityLifecycleAndTopologyService esvc;
    Check(esvc.GetWorldRuntime() != nullptr &&
              esvc.GetWorldRuntime()->GetProfile() == WorldRuntimeProfile::RELATIONS,
          "P1-Kernel: EntityLifecycleAndTopologyService runs on RELATIONS WorldRuntime");
    const CommonResourceRef ea{"worldloom.local", "entity", "A"};
    const CommonResourceRef eb{"worldloom.local", "entity", "B"};
    EntityRecord era;
    era.entity_ref = ea;
    era.resource = 10;
    EntityRecord erb;
    erb.entity_ref = eb;
    erb.resource = 20;
    esvc.UpsertEntity(std::move(era));
    esvc.UpsertEntity(std::move(erb));
    RelationFactRecord fact;
    fact.fact_id = "f1";
    fact.kind = "link";
    fact.from = ea;
    fact.to = eb;
    esvc.AddRelationFact(std::move(fact), true);
    Check(esvc.FactCountForPair(ea, eb, true) == 1u &&
              esvc.GetWorldRuntime()->Snapshot().relations.IsPresent() &&
              !esvc.GetWorldRuntime()->Snapshot().relations.Get()->facts.empty(),
          "P1-Kernel: AddRelationFact records relation fact in RELATIONS runtime and CSR projection");

    WorldRuntime qrt(WorldAddress{91, 1});
    Require(qrt.CreateEntity(PersistentIdentity{1}, {{1u, PropertyValue(std::string("row-a"))}}).Succeeded(), "q e1");
    Require(qrt.CreateEntity(PersistentIdentity{2}, {{1u, PropertyValue(std::string("row-b"))}}).Succeeded(), "q e2");
    ComposedQueryPaginationService qsvc;
    const auto cap_rev = qsvc.CaptureRuntimeSnapshot(qrt, 1u, 5u);
    qsvc.BindWorldRuntime("W-Q", &qrt, PersistentIdentity{1}, 1u);
    Check(cap_rev == 5u && qsvc.GetCapturedCheckpoint(5u) != nullptr,
          "P1-Kernel: ComposedQueryPaginationService captures live WorldCheckpoint");

    ContentAndComputationReuseService rsvc;
    WorldRuntime trt(WorldAddress{92, 1});
    Require(trt.CreateEntity(PersistentIdentity{7}, {{1u, PropertyValue(std::string("gold_ore"))}}).Succeeded(), "t e7");
    rsvc.BindTargetWorldRuntime("W-R", &trt);
    rsvc.IndexWorldRuntimeSnapshot("W-R", trt.Snapshot(), 1u);
    IndexedMaterialRequest mreq;
    mreq.compact_memory_index = 7u;
    mreq.world_context = "W-R";
    const auto resolved = rsvc.EvaluateIndexedMaterial(mreq);
    Check(resolved.ok && resolved.output == "computed(gold_ore)",
          "P1-Kernel: ContentAndComputationReuseService indexes and resolves live WorldSnapshot materials");

    DataRetentionAndDisposalService ret_svc;
    Check(ret_svc.IngestFromWorldRuntime(qrt, "cp-kernel") && ret_svc.VerifyAuditChainIntegrity(),
          "P1-Kernel: DataRetentionAndDisposalService ingests live WorldCheckpoint and preserves hash chain");
}

void TestSensoryNarrativeExternalServices() {
    WorldRuntime srt(WorldAddress{94, 1});
    Require(srt.CreateEntity(PersistentIdentity{1}, {{1u, PropertyValue(i64{5})}}).Succeeded(), "s e1");
    Require(srt.RegisterRule(1, [](const ActionSnapshot&) {
        ActionEvaluation ev;
        ev.state = ActionState::COMPLETED;
        ev.mutations.push_back({PersistentIdentity{1}, 1u, MutationOp::ADD, PropertyValue(i64{7})});
        return ev;
    }) == ErrorCode::SUCCESS, "s rule");
    Require(srt.SubmitAction(ActionRequest{WorldAddress{94, 1}, PersistentIdentity{1}, PersistentIdentity{1}, 1}).Succeeded(), "s act");

    SubscriptionDeliveryService sub_svc;
    sub_svc.BindWorldRuntime(&srt, PersistentIdentity{1}, 1u);
    Check(sub_svc.SyncFromWorldRuntime() > 0u, "P1-Sensory: SyncFromWorldRuntime ingests live WorldEvents");
    std::vector<u8> swlc1;
    Check(sub_svc.ExportCheckpointWlc1(&swlc1) && swlc1.size() >= 4u,
          "P1-Sensory: SubscriptionDeliveryService exports valid WLC1 checkpoint");

    McpBridgeService bridge;
    bridge.BindKernelEventSource(&srt);
    const Value listen_req(Value::Object{
        {"jsonrpc", Value("2.0")},
        {"id", Value(Decimal{"1e0"})},
        {"method", Value("subscriptions/listen")},
        {"params", Value(Value::Object{{"afterCursor", Value("0")}})},
    });
    const Value listen_resp = bridge.ProcessJsonRpcValue(listen_req);
    const Value* lres = Member(listen_resp, "result");
    const Value* notifs = lres ? Member(*lres, "notifications") : nullptr;
    Check(notifs != nullptr && std::get<Value::Array>(notifs->data).size() >= 1u,
          "P1-External-MCP: BindKernelEventSource surfaces live WorldRuntime events on subscriptions/listen");

}

void TestPackageAuthoringExtensionEvolutionConformance() {
    const auto ext_dir = MakeTempDir("ext_pkg");
    AuthoringWorkbenchService wb("worldloom.local");
    ModelExecutionService exec(wb.Authorization(), wb.Operations(), wb.Budgets(), "worldloom.local");
    AgentExtensionWorkbench ext(wb, exec);
    const CommonPrincipalRef author{"worldloom.local", "author"};
    const CommonScope scope_gen{
        CommonResourceRef{"worldloom.local", "project", "P-GEN"},
        CommonResourceRef{"worldloom.local", "world", "W-GENERIC"},
        CommonResourceRef{"worldloom.local", "instance", "I-GENERIC"},
        std::nullopt, std::nullopt};
    GrantWbPerms(wb.Authorization(), author, scope_gen.project);

    const auto prof = wb.ScalarProfileRef();
    const auto d_res = ext.InvokeToolValue(
        "worldloom_create_world_draft",
        MakeWbArgs(scope_gen, prof, "bk-p1-d0",
                   Value(Value::Object{{"schema", wb.SchemaRefFor("DefinitionBody").ToValue()},
                                       {"semantics", wb.ScalarSemanticsRef().ToValue()}})),
        author);
    Require(d_res.Succeeded(), "create generic draft");
    CommonDraftRecord drec;
    Require(CommonDraftRecord::FromValue(d_res.data->value, drec), "parse drec");
    const auto val_r = ext.InvokeToolValue(
        "worldloom_validate_world_draft",
        MakeWbArgs(scope_gen, prof, "bk-p1-val",
                   Value(Value::Object{
                       {"draft", drec.draft.ToValue()},
                       {"catalog", wb.CatalogSnapshotRef().ToValue()},
                       {"semantics", wb.ScalarSemanticsRef().ToValue()},
                       {"execution_profile", wb.DefaultExecutionProfileRef().ToValue()},
                   })),
        author);
    Require(val_r.Succeeded(), "val generic");
    CommonValidationReport vrep;
    Require(CommonValidationReport::FromValue(val_r.data->value, vrep), "parse vrep");
    const auto prev_r = ext.InvokeToolValue(
        "worldloom_preview_world",
        MakeWbArgs(scope_gen, prof, "bk-p1-prev",
                   Value(Value::Object{
                       {"draft", drec.draft.ToValue()},
                       {"validation", vrep.reference.ToValue()},
                       {"recipe", CommonTypedValue{wb.SchemaRefFor("Identifier"), Value("gen-prev")}.ToValue()},
                       {"inputs", Value(Value::Array{})},
                       {"queries", Value(Value::Array{CommonTypedValue{wb.SchemaRefFor("Identifier"), Value("status")}.ToValue()})},
                       {"execution_profile", wb.DefaultExecutionProfileRef().ToValue()},
                   })),
        author);
    Require(prev_r.Succeeded(), "prev generic");
    CommonPreviewResult prep;
    Require(CommonPreviewResult::FromValue(prev_r.data->value, prep), "parse prep");
    Check(prep.results.size() == 1u && Member(prep.results.front().value, "kernel_revision") != nullptr,
          "P1-Package: Preview runs isolated kernel::WorldRuntime and records kernel_revision");

    const auto pub_r = ext.InvokeToolValue(
        "worldloom_publish_world",
        MakeWbArgs(scope_gen, prof, "bk-p1-pub",
                   Value(Value::Object{
                       {"draft", drec.draft.ToValue()},
                       {"validation", vrep.reference.ToValue()},
                       {"preview", prep.reference.ToValue()},
                       {"dependencies", Value(Value::Array{})},
                   })),
        author);
    Require(pub_r.Succeeded(), "pub generic");
    CommonWorldReleaseRecord rel;
    Require(CommonWorldReleaseRecord::FromValue(pub_r.data->value, rel), "parse rel");
    const auto cw_r = ext.InvokeToolValue(
        "worldloom_create_world",
        MakeWbArgs(scope_gen, prof, "bk-p1-cw",
                   Value(Value::Object{
                       {"release", rel.reference.ToValue()},
                       {"initial", CommonTypedValue{wb.SchemaRefFor("Identifier"), Value(Value::Object{{"initial_time", Value("1")}})}.ToValue()},
                       {"execution_profile", wb.DefaultExecutionProfileRef().ToValue()},
                   })),
        author);
    Require(cw_r.Succeeded(), "create generic world");
    CommonInstanceResult inst;
    Require(CommonInstanceResult::FromValue(cw_r.data->value, inst), "parse inst");

    const auto opening = wb.GetWorldKernelSnapshot(inst.world);
    Require(opening && opening == ext.GetExtensionWorldSnapshot(inst.world),
            "P1-Package: Extensions observe the workbench runtime without creating a second world");

    const auto q_gen = ext.InvokeToolValue(
        "worldloom_query_world",
        MakeWbArgs(scope_gen, prof, std::nullopt,
                   Value(Value::Object{
                       {"world", inst.boundary.ToValue()},
                       {"query", CommonTypedValue{wb.SchemaRefFor("Identifier"), Value("state")}.ToValue()},
                       {"mode", Value("read_only")},
                       {"view", CommonTypedValue{wb.SchemaRefFor("Identifier"), Value("player")}.ToValue()},
                   })),
        author);
    Require(q_gen.Succeeded(), "query generic world");
    CommonWorldQueryResult gq;
    Require(CommonWorldQueryResult::FromValue(q_gen.data->value, gq), "parse gq");
    Check(!Member(gq.answer.value, "release") && !Member(gq.answer.value, "extension_source") &&
          Member(gq.answer.value, "initial") && Member(gq.answer.value, "world_time"),
          "P1-Package: Player query keeps world data and omits author metadata");
    const auto unknown = ext.InvokeToolValue("worldloom_submit_action",
        MakeWbArgs(scope_gen, prof, "bk-generic-unknown", Value(Value::Object{
            {"world", inst.boundary.ToValue()}, {"action", Value("unbound")}})), author);
    Check(unknown.operation && unknown.operation->status == OperationStatus::REJECTED &&
          opening == ext.GetExtensionWorldSnapshot(inst.world),
          "An unbound action name cannot change the target world");

    // Verify AuthoringWorkbenchService WLC1 checkpoint + cold reload + restore.
    const auto ck_r = wb.InvokeToolValue(
        "worldloom_create_checkpoint",
        MakeWbArgs(scope_gen, prof, "bk-p1-ckpt",
                   Value(Value::Object{
                       {"world", inst.boundary.ToValue()},
                       {"destination", CommonTypedValue{wb.SchemaRefFor("Identifier"), Value("local")}.ToValue()},
                       {"storage_profile", wb.WalStorageProfileRef().ToValue()},
                   })),
        author);
    Require(ck_r.Succeeded(), "create ckpt");
    CommonCheckpointResult ckr;
    Require(CommonCheckpointResult::FromValue(ck_r.data->value, ckr), "parse ckr");
    auto checkpoint_at = [&](const CommonSnapshotRef& boundary, const char* key) {
        return wb.InvokeToolValue("worldloom_create_checkpoint", MakeWbArgs(scope_gen, prof, key, Value(Value::Object{
            {"world", boundary.ToValue()}, {"destination", CommonTypedValue{wb.SchemaRefFor("Identifier"), Value("local")}.ToValue()},
            {"storage_profile", wb.WalStorageProfileRef().ToValue()}})), author);
    };
    auto stale = inst.boundary;
    stale.revision = "99999";
    const auto stale_result = checkpoint_at(stale, "bk-stale-checkpoint");
    Check(stale_result.operation && stale_result.operation->status == OperationStatus::REJECTED,
          "A workbench checkpoint cannot substitute its head for a requested revision");
    Require(wb.WithWorldKernelRuntime(inst.world, [](WorldRuntime& runtime) {
        return runtime.CreateEntity({401}, {{1, PropertyValue(std::int64_t{77})}}).Succeeded();
    }), "change the kernel at the workbench boundary");
    Check(ext.GetExtensionWorldSnapshot(inst.world) == wb.GetWorldKernelSnapshot(inst.world),
          "Extensions immediately see new entities in the live workbench runtime");
    const auto changed_result = checkpoint_at(inst.boundary, "bk-changed-state");
    CommonCheckpointResult changed_checkpoint;
    Require(changed_result.data && CommonCheckpointResult::FromValue(changed_result.data->value, changed_checkpoint),
            "create a checkpoint after a kernel edit");
    Check(changed_checkpoint.checkpoint.content_id != ckr.checkpoint.content_id,
          "Kernel contents contribute to the workbench checkpoint identity");
    const Value creation(Value::Object{{"release", rel.reference.ToValue()},
        {"initial", CommonTypedValue{wb.SchemaRefFor("Identifier"), Value(Value::Object{{"initial_time", Value("1")}})}.ToValue()},
        {"execution_profile", wb.DefaultExecutionProfileRef().ToValue()}});
    const auto duplicate = wb.InvokeToolValue("worldloom_create_world", MakeWbArgs(scope_gen, prof, "bk-duplicate-world", creation), author);
    Check(duplicate.operation && duplicate.operation->status == OperationStatus::REJECTED &&
          wb.GetWorldKernelSnapshot(inst.world)->entities.contains({401}), "Creating an existing world preserves its live state");
    auto other_scope = scope_gen;
    other_scope.world = CommonResourceRef{"worldloom.local", "world", "W-OTHER"};
    other_scope.instance = CommonResourceRef{"worldloom.local", "instance", "I-OTHER"};
    const auto another = wb.InvokeToolValue("worldloom_create_world", MakeWbArgs(other_scope, prof, "bk-other-world", creation), author);
    CommonInstanceResult other;
    Require(another.data && CommonInstanceResult::FromValue(another.data->value, other), "create another instance of the same release");
    const auto wrong_target = wb.InvokeToolValue("worldloom_restore_checkpoint", MakeWbArgs(other_scope, prof, "bk-other-restore",
        Value(Value::Object{{"checkpoint", changed_checkpoint.checkpoint.ToValue()}, {"target", other.boundary.ToValue()},
            {"execution_profile", wb.DefaultExecutionProfileRef().ToValue()}, {"storage_profile", wb.WalStorageProfileRef().ToValue()}})), author);
    Check(wrong_target.operation && wrong_target.operation->status == OperationStatus::REJECTED &&
          !wb.GetWorldKernelSnapshot(other.world)->entities.contains({401}), "Restore preserves the other instance and its kernel address");
    const auto numeric = ext.InvokeToolValue("worldloom_submit_action",
        MakeWbArgs(scope_gen, prof, "bk-generic-rule", Value(Value::Object{
            {"world", inst.boundary.ToValue()}, {"action", Value("mutate")},
            {"rule_id", Value("1")}, {"actor_entity", Value("1")}})), author);
    Require(numeric.Succeeded() && numeric.data && Member(numeric.data->value, "action_id") &&
            Member(numeric.data->value, "revision") &&
            ext.GetExtensionWorldSnapshot(inst.world) == wb.GetWorldKernelSnapshot(inst.world),
            "A numeric rule dispatches to the workbench kernel");
    Require(ext.SaveToDirectory(ext_dir.string()), "save workbench+ext");
    Value extension_doc;
    Require(op_detail::ReadJsonFile((ext_dir / "extensions.json").string(), extension_doc) &&
            Member(extension_doc, "worlds") && *Member(extension_doc, "worlds") == Value(Value::Array{}),
            "An ordinary world persists no additional runtime in the extension store");
    AuthoringWorkbenchService wb2("worldloom.local");
    ModelExecutionService exec2(wb2.Authorization(), wb2.Operations(), wb2.Budgets(), "worldloom.local");
    AgentExtensionWorkbench ext2(wb2, exec2);
    Require(ext2.LoadFromDirectory(ext_dir.string()), "reload workbench+ext");
    const auto receipt = ext2.InvokeToolValue("worldloom_get_action_result",
        MakeWbArgs(scope_gen, prof, std::nullopt, Value(Value::Object{
            {"lookup", CommonOperationLookup{std::nullopt, std::string("bk-generic-rule"),
                std::string("worldloom_submit_action")}.ToValue()}})), author);
    Require(receipt.Succeeded() && receipt.data &&
            Member(receipt.data->value, "action_id") && Member(receipt.data->value, "revision") &&
            *Member(receipt.data->value, "action_id") == *Member(numeric.data->value, "action_id") &&
            *Member(receipt.data->value, "revision") == *Member(numeric.data->value, "revision") &&
            Member(receipt.data->value, "world_ref") && *Member(receipt.data->value, "world_ref") == inst.world.ToValue(),
            "Reloaded action receipts preserve world, action and revision identifiers");
    const auto resumed_publish = wb2.InvokeToolValue("worldloom_publish_world",
        MakeWbArgs(scope_gen, prof, "bk-publish-after-restart", Value(Value::Object{
            {"draft", drec.draft.ToValue()}, {"validation", vrep.reference.ToValue()}, {"preview", prep.reference.ToValue()},
            {"dependencies", Value(Value::Array{})}})), author);
    Check(resumed_publish.data.has_value(), "Cold reload preserves the validated draft and its matching preview");
    const auto rst_r = wb2.InvokeToolValue(
        "worldloom_restore_checkpoint",
        MakeWbArgs(scope_gen, prof, "bk-p1-rst",
                   Value(Value::Object{
                       {"checkpoint", ckr.checkpoint.ToValue()},
                       {"target", inst.boundary.ToValue()},
                       {"execution_profile", wb2.DefaultExecutionProfileRef().ToValue()},
                       {"storage_profile", wb2.WalStorageProfileRef().ToValue()},
                   })),
        author);
    Check(rst_r.Succeeded() && wb2.GetWorldKernelSnapshot(inst.world).has_value() &&
              ext2.GetExtensionWorldSnapshot(inst.world) == wb2.GetWorldKernelSnapshot(inst.world),
          "P1-Package: Cold reload and checkpoint restore retain one shared world");
    Check(!wb2.GetWorldKernelSnapshot(inst.world)->entities.contains({401}), "Restore reconstructs the selected kernel boundary");
    Require(wb2.WithWorldKernelRuntime(inst.world, [](WorldRuntime& runtime) {
        return runtime.CreateEntity({402}, {}).Succeeded();
    }), "mark the live state before an unsuccessful reload");
    Value damaged;
    const auto wb_path = (ext_dir / "workbench.json").string();
    Require(op_detail::ReadJsonFile(wb_path, damaged), "read the checkpoint store");
    for (auto& [key, value] : std::get<Value::Object>(damaged.data)) {
        if (key != "kernel_checkpoints") continue;
        auto& saved = std::get<Value::Array>(value.data).front();
        for (auto& [field, item] : std::get<Value::Object>(saved.data))
            if (field == "kernel_wlc1") item = Value("00");
    }
    Require(op_detail::WriteJsonFileAtomically(wb_path, damaged), "set an unreadable saved checkpoint");
    Check(!wb2.LoadFromDirectory(ext_dir.string()) && wb2.GetWorldKernelSnapshot(inst.world)->entities.contains({402}),
          "A failed cold load preserves the complete live workbench");
    RemoveTempDir(ext_dir);

    // P0 Operator + Evolution / ODE / GOAP / Learning
    WorldRuntime c_rt(WorldAddress{95, 1});
    const PersistentIdentity ce{1};
    Require(c_rt.CreateEntity(ce, {{1u, PropertyValue(0.0)}, {2u, PropertyValue(0.0)}}).Succeeded(), "coupled entity");
    const CoupledSolverConfig scfg{0.0, 0.0, 64u, 1e-7, true, {CommonResourceRef{"worldloom.local", "solver", "j"}, "1", "s"}};
    const auto solved = CoupledSolverService::SolveOnWorldRuntime(
        c_rt, ce, 1u, 2u, scfg, [](double y) { return (y + 2.0) / 2.0; }, [](double x) { return x / 2.0; });
    const auto c_snap = c_rt.Snapshot();
    Check(solved.converged && solved.adopted &&
              std::abs(std::get<double>(c_snap.ReadField(ce, 1u)->StorageValue()) - 4.0 / 3.0) <= 1e-6 &&
              std::abs(std::get<double>(c_snap.ReadField(ce, 2u)->StorageValue()) - 2.0 / 3.0) <= 1e-6,
          "P1-Evolution: CoupledSolverService::SolveOnWorldRuntime commits fixed point via WorldPatchBatch");

    WorldRuntime ode_rt(WorldAddress{96, 1});
    const PersistentIdentity oe{1};
    Require(ode_rt.CreateEntity(oe, {{1u, PropertyValue(1.0)}}).Succeeded(), "ode entity");
    WorldOdeBinding ode_bind;
    ode_bind.AddStateField(oe, 1u, OdeVariableBound{.clamp_min = true, .min_value = 0.0,
                                                  .clamp_max = true, .max_value = 10.0});
    const auto ode_rc = CoupledSolverService::IntegrateOdeOnWorldRuntime(
        ode_rt, oe, ode_bind, 0.5,
        [](f64, std::span<const f64> y, std::span<const f64>, std::span<f64> dydt) { dydt[0] = -y[0]; },
        0.05);
    const double y_after = std::get<double>(ode_rt.Snapshot().ReadField(oe, 1u)->StorageValue());
    Check(ode_rc == ErrorCode::SUCCESS && std::abs(y_after - std::exp(-0.5)) < 1e-5,
          "P1-Evolution: IntegrateOdeOnWorldRuntime steps WorldSnapshot via GenericRK4Solver & WorldPatchBatch");


}

} // namespace

int main() {
    try {
        TestKernelServicesRuntimeAndOperators();
        TestSensoryNarrativeExternalServices();
        TestPackageAuthoringExtensionEvolutionConformance();
    } catch (const std::exception& e) {
        std::fprintf(stderr, "UNCAUGHT EXCEPTION: %s\n", e.what());
        std::fflush(stderr);
        return 1;
    }

    if (g_failures != 0) {
        std::fprintf(stderr, "FAILED %u/%u checks\n", g_failures, g_checks);
        return 1;
    }
    std::printf("P1 runtime services integration checks: %u/%u passed\n", g_checks, g_checks);
    return 0;
}
