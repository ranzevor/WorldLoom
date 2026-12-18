#include <worldloom/core/json.hpp>
#include <worldloom/kernel/csr_graph.hpp>
#include <worldloom/kernel/definition_catalog.hpp>
#include <worldloom/kernel/m1_ode_solver.hpp>
#include <worldloom/kernel/occ_transaction.hpp>
#include <worldloom/kernel/sparse_set.hpp>
#include <worldloom/kernel/state_derivation.hpp>
#include <worldloom/kernel/wal_persistence.hpp>
#include <worldloom/kernel/world_runtime.hpp>
#include <worldloom/driver/boids_flocking.hpp>
#include <worldloom/driver/cellular_wildfire.hpp>
#include <worldloom/driver/driver_abi.hpp>
#include <worldloom/driver/hydrology_swe.hpp>
#include <worldloom/driver/minkowski_ccd.hpp>
#include <worldloom/driver/navmesh_pathfinder.hpp>
#include <worldloom/driver/patch_compaction.hpp>
#include <worldloom/driver/service_router.hpp>
#include <worldloom/sensory/multisensory_pipeline.hpp>
#include <worldloom/sensory/raycast_los.hpp>
#include <worldloom/narrative/agent_drives_homeostasis.hpp>
#include <worldloom/narrative/episodic_memory_store.hpp>
#include <worldloom/narrative/epistemic_belief_graph.hpp>
#include <worldloom/narrative/goap_action_planner.hpp>
#include <worldloom/external/deltablock_broadcast.hpp>
#include <worldloom/external/quadtree_aoi.hpp>
#include <worldloom/observability/three_way_merge.hpp>
#include <worldloom/observability/time_travel_fork_tree.hpp>

#include <cassert>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <iostream>
#include <memory>
#include <unordered_map>
#include <vector>

using namespace worldloom::core;
using namespace worldloom::kernel;
using namespace worldloom::driver;
using namespace worldloom::sensory;
using namespace worldloom::narrative;
using namespace worldloom::external;
using namespace worldloom::observability;

namespace {

constexpr u32 kFieldPosX = 1;
constexpr u32 kFieldPosY = 2;
constexpr u32 kFieldPosZ = 3;
constexpr u32 kFieldVelX = 4;
constexpr u32 kFieldVelY = 5;
constexpr u32 kFieldVelZ = 6;
constexpr u32 kFieldHealth = 7;
constexpr u32 kFieldTemp = 8;
constexpr u32 kFieldHunger = 9;
constexpr u32 kFieldGoal = 10;
constexpr u32 kFieldVeg = 11;
constexpr u32 kFieldPrey = 12;
constexpr u32 kFieldPred = 13;
constexpr u32 kFieldWater = 14;

void TestKernelRuntimeConvergenceAndWal() {
    WorldAddress addr{42, 1};
    RelationOptions rel_opts{};
    rel_opts.limits.source = {"p0.test", 1, 1};
    RelationTypeDefinition pack_type{};
    pack_type.key = RelationTypeKey{1, 1};
    pack_type.meaning = "pack_link";
    pack_type.source = {"p0.test", 1, 1};
    pack_type.roles = {RelationRoleDefinition{1, "member", 0, 2, false}};
    pack_type.attributes.emplace(1, RelationAttributeDefinition{1, PropertyValueKind::REAL, false, "strength", ""});
    rel_opts.types.emplace(pack_type.key, pack_type);

    WorldRuntime rt(addr, 1, 0, 1, 1, rel_opts);
    const PersistentIdentity hero{1}, wolf1{2}, wolf2{3}, eco{4};
    assert(rt.CreateEntity(hero).Succeeded());
    assert(rt.CreateEntity(wolf1).Succeeded());
    assert(rt.CreateEntity(wolf2).Succeeded());
    assert(rt.CreateEntity(eco).Succeeded());

    // 1. SchemaStateDerivationEngine + DefinitionCatalog defaults
    Value def_json;
    assert(ParseJson(R"({"default_fields":{"7":100.0,"9":20.0}})", def_json) == JsonError::NONE);
    DefinitionCatalog cat;
    const auto passthrough = [](const DefinitionBody&, const DefinitionSnapshot&, Value&,
                                DefinitionDiagnostic*, const ResourceRef*) {
        return DefinitionError::NONE;
    };
    const std::string_view schema_bytes = "p0-proto-schema";
    const std::string_view sem_bytes = "p0-proto-sem";
    const auto s_span = std::span<const std::uint8_t>(
        reinterpret_cast<const std::uint8_t*>(schema_bytes.data()), schema_bytes.size());
    const auto m_span = std::span<const std::uint8_t>(
        reinterpret_cast<const std::uint8_t*>(sem_bytes.data()), sem_bytes.size());
    const VersionRef schema_ref{{"p0", "schema", "proto"}, "1", definition_detail::Digest(s_span)};
    const VersionRef sem_ref{{"p0", "semantics", "proto"}, "1", definition_detail::Digest(m_span)};
    assert(cat.RegisterArtifact(schema_ref, s_span, cat.Snapshot().Revision(), passthrough) == DefinitionError::NONE);
    assert(cat.RegisterArtifact(sem_ref, m_span, cat.Snapshot().Revision()) == DefinitionError::NONE);
    DefinitionBody def_body{};
    def_body.schema = schema_ref;
    def_body.semantics = sem_ref;
    def_body.content = def_json;
    CompiledDefinition compiled;
    assert(cat.Compile(def_body, compiled) == DefinitionError::NONE);
    DefinitionLease hero_lease;
    assert(cat.Register(compiled, {"p0", "prototype", "hero"}, "1", {"p0", "operation", "seed"},
                        cat.Snapshot().Revision(), hero_lease) == DefinitionError::NONE);

    // 2. WorldOccArbitrator initializes fields & relation facts in live WorldRuntime
    WorldOccArbitrator occ(rt.Snapshot().revision);
    auto init_tx = occ.Begin();
    init_tx.RecordWrite(hero, kFieldPosX, PropertyValue(12.0));
    init_tx.RecordWrite(hero, kFieldPosY, PropertyValue(2.0));
    init_tx.RecordWrite(hero, kFieldPosZ, PropertyValue(12.0));
    init_tx.RecordWrite(hero, kFieldHealth, PropertyValue(100.0));
    init_tx.RecordWrite(wolf1, kFieldPosX, PropertyValue(25.0));
    init_tx.RecordWrite(wolf1, kFieldPosZ, PropertyValue(12.0));
    init_tx.RecordWrite(eco, kFieldVeg, PropertyValue(120.0));
    init_tx.RecordWrite(eco, kFieldPrey, PropertyValue(60.0));
    init_tx.RecordWrite(eco, kFieldPred, PropertyValue(10.0));
    init_tx.RecordWrite(eco, kFieldWater, PropertyValue(150.0));
    init_tx.relation_effects.push_back(RelationEffect{
        RelationEffectKind::CREATE, RelationIdentity{},
        RelationFactSpec{RelationTypeKey{1, 1}, {{1, wolf1}, {1, wolf2}}, {{1, PropertyValue(1.0)}}, 0, std::nullopt}
    });
    assert((occ.ValidateAndApplyToRuntime<WorldRuntime, StateMutation, ActionEvaluation, ActionRequest, ActionReceipt>(
        rt, init_tx, 1, hero) == ErrorCode::SUCCESS));

    const auto derived_hero = SchemaStateDerivationEngine::DeriveFromCatalog(
        cat.Snapshot(), hero_lease.Record()->reference, {}, rt.Snapshot().entities.at(hero));
    assert(std::get<f64>(derived_hero.at(kFieldHealth).StorageValue()) == 100.0);
    assert(std::get<f64>(derived_hero.at(kFieldHunger).StorageValue()) == 20.0);

    // 3. RelationCsrGraph indexes live RelationFacts from WorldRuntime
    RelationCsrGraph csr;
    assert(csr.BuildFromRuntime(rt, rt.Snapshot().time, 1));
    assert(csr.HasRelationBetween(wolf1, wolf2, RelationTypeKey{1, 1}));

    // 4. WorldFieldColumnProjection projects & updates sparse columns
    auto x_col = WorldFieldColumnProjection::ProjectRealColumn(rt.Snapshot(), kFieldPosX);
    assert(x_col.Size() == 2 && *x_col.Get(hero) == 12.0);
    const auto x_muts = WorldFieldColumnProjection::EmitMutationsFromColumn(x_col, kFieldPosX);
    assert(x_muts.size() == 2);

    // 5. WorldOdeBinding steps continuous ecology directly on snapshot
    WorldOdeBinding eco_ode;
    const OdeVariableBound non_neg{true, 0.0, false, 0.0};
    eco_ode.AddStateField(eco, kFieldVeg, non_neg);
    eco_ode.AddStateField(eco, kFieldPrey, non_neg);
    eco_ode.AddStateField(eco, kFieldPred, non_neg);
    eco_ode.AddStateField(eco, kFieldWater, non_neg);
    std::vector<StateMutation> ode_muts;
    assert(eco_ode.StepSnapshot(rt.Snapshot(), 1.0, EcologyOdePreset::Evaluate, ode_muts, 0.25));
    assert(ode_muts.size() == 4);

    // 6. WorldDeltaWalBridge persists & replays StateMutations over WAL1/WMD1
    const auto wal_dir = std::filesystem::current_path() /
        ("p0-wal-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    std::filesystem::create_directories(wal_dir);
    const auto wal_file = (wal_dir / "p0.wal").string();
    {
        WalWriter writer;
        assert(writer.Open(wal_file.c_str(), false) == ErrorCode::SUCCESS);
        assert(WorldDeltaWalBridge::AppendWorldMutations(writer, rt.Snapshot().revision, 1, ode_muts) == ErrorCode::SUCCESS);
        assert(writer.Flush() == ErrorCode::SUCCESS && writer.Close() == ErrorCode::SUCCESS);
    }
    std::vector<WorldWalDeltaRecord> replayed;
    assert(WorldDeltaWalBridge::ReadWorldMutations(wal_file.c_str(), 0, replayed) == ErrorCode::SUCCESS);
    assert(replayed.size() == 1 && replayed[0].mutations.size() == 4);
    std::error_code ec;
    std::filesystem::remove_all(wal_dir, ec);

    // 7. WorldCapabilityRouter + Wildfire + Boids -> WorldPatchCompactor -> WorldRuntime
    ChunkedCellularFireSolver fire(16, 20.0f);
    assert(fire.Ignite(12, 12, 700.0f, 15.0f, 5));
    WildfireDriverFieldMapping wf_map{};
    wf_map.pos_x_field = kFieldPosX;
    wf_map.pos_z_field = kFieldPosZ;
    wf_map.temp_field = kFieldTemp;
    wf_map.health_field = kFieldHealth;
    auto wf_drv = std::make_shared<ChunkedWildfireDriver>(fire, wf_map);
    assert(wf_drv->Initialize({std::string(CapabilityKeys::kCellularFire), 100, {}}) == ErrorCode::SUCCESS);

    DynamicBoidsFlockingSolver boids;
    assert(boids.AddBoid(BoidAgent{wolf2, {10, 2, 10}, {1, 0, 0}, 1, 0}));
    auto boids_drv = std::make_shared<BoidsFlockingDriver>(boids);
    assert(boids_drv->Initialize({std::string(CapabilityKeys::kBoidsFlocking), 100, {}}) == ErrorCode::SUCCESS);

    WorldCapabilityRouter router;
    assert(router.RegisterDriver(std::string(CapabilityKeys::kCellularFire), wf_drv, 100) == ErrorCode::SUCCESS);
    assert(router.RegisterDriver(std::string(CapabilityKeys::kBoidsFlocking), boids_drv, 100) == ErrorCode::SUCCESS);

    const auto snap = rt.Snapshot();
    WorldDriverContext dctx{};
    dctx.BindFromSnapshot(snap, 0.25, 1);
    const std::string_view pipeline[] = {CapabilityKeys::kCellularFire, CapabilityKeys::kBoidsFlocking};
    WorldPatchBatch piped_batch;
    assert(router.ExecutePipeline(pipeline, dctx, piped_batch) == ErrorCode::SUCCESS);
    assert(WorldPatchCompactor::Compact(piped_batch) == ErrorCode::SUCCESS);
    const auto receipt = piped_batch.ApplyToRuntime(rt, 99, hero);
    assert(receipt.Succeeded());
    assert(std::get<f64>(rt.ReadField(hero, kFieldHealth)->StorageValue()) < 100.0);
}

void TestDriversSensoryNarrativeExternalObservability() {
    // Physics 3D/2D + Fluid reaction + Pathfinding + Sensory raycast + Smoke extinction
    const VoxelSampler3D vox3 = [](i32 x, i32 y, i32 z) -> VoxelCellInfo {
        if (y <= 0 || (x == 3 && y == 1 && z == 0)) return {VoxelSolidity::SOLID};
        return {VoxelSolidity::EMPTY};
    };
    const auto move3 = SweptAABB3D::MoveAndSlide({2.4f, 1.91f, 0.5f}, {0.3f, 0.9f, 0.3f}, {2.0f, -0.1f, 0.0f}, 0.5f, vox3, 1.1f);
    assert(move3.stepped_up);
    const auto path3 = VoxelPathfinder3D::FindPath(0, 1, 0, 5, 1, 0, vox3);
    assert(path3.found);

    const auto vray = VoxelRaycast3D({0.5f, 1.5f, 0.5f}, {1, 0, 0}, 10.0f,
        [&](i32 x, i32 y, i32 z) { return vox3(x, y, z).solidity == VoxelSolidity::SOLID; });
    assert(vray.hit && vray.voxel_x == 3);

    ChunkedVoxelFluidSolver fluid(true);
    fluid.RegisterInteractionRule(FluidInteractionRule{1, 2, 49, true, true});
    std::unordered_map<u64, u32> blocks;
    auto bkey = [](i32 x, i32 y, i32 z) { return (u64(u32(x)) << 40) ^ (u64(u32(y)) << 20) ^ u64(u32(z)); };
    fluid.SetSolidQuery([&](i32 x, i32 y, i32 z) { return y <= 0 || blocks.contains(bkey(x, y, z)); });
    fluid.SetSolidPlace([&](i32 x, i32 y, i32 z, u32 id) { blocks[bkey(x, y, z)] = id; });
    fluid.SetFluid(1, 2, 1, 1, 8);
    fluid.SetFluid(1, 1, 1, 2, 8);
    for (u64 t = 1; t <= 4; ++t) static_cast<void>(fluid.StepFrontier(t));
    assert(blocks[bkey(1, 1, 1)] == 49);

    // Narrative: Drives + Beliefs JSON + Memory JSON + GOAP
    ConfigurableDrivesModel dmodel;
    dmodel.AddChannel(DriveChannelDef{1, 101, kFieldHunger, "hunger", 0, 100, 1.0f, 0, 60, 0.15f, 1, 80, 1});
    AgentDrivesState dst{};
    dst.values[1] = 85.0f;
    assert(dmodel.ArbitrateTopGoal(dst, 1) == 101);

    EpistemicBeliefStore beliefs(16);
    beliefs.ExecuteFactDebunking(PersistentIdentity{5}, 1, PropertyValue(std::string("safe")), 10, 50);
    EpistemicBeliefStore beliefs2;
    assert(beliefs2.DeserializeFromJson(beliefs.SerializeToJson()));
    assert(std::get<std::string>(beliefs2.FindBelief(PersistentIdentity{5}, 1)->claim_value.StorageValue()) == "safe");

    DynamicAgentMemoryStore mem(8);
    EpisodicMemoryRecord mrec{};
    mrec.memory_id = 1;
    mrec.summary = "obsidian_formed";
    assert(mem.InsertMemory(mrec) == 0);
    DynamicAgentMemoryStore mem2(8);
    assert(mem2.DeserializeFromJson(mem.SerializeToJson()) && mem2.GetRecord(0)->summary == "obsidian_formed");

    // External: AOI signed chunks + WLD3 + WLC4
    ChunkedSpatialAoiIndex aoi(16.0f, true, 1, 1);
    static_cast<void>(aoi.UpsertEntity(PersistentIdentity{1}, {-32.0f, 64.0f, 16.0f}));
    assert(!aoi.QueryEntitiesInRadius({-32.0f, 64.0f, 16.0f}, 2.0f).empty());

    std::vector<u8> wire;
    const std::vector<StateMutation> sm{{PersistentIdentity{1}, 1, MutationOp::SET, PropertyValue(42.0)}};
    assert(SchemaDeltaCodec::Encode(7, sm, wire) == ErrorCode::SUCCESS);
    SchemaDeltaPacket pkt{};
    assert(SchemaDeltaCodec::Decode(wire, pkt) == ErrorCode::SUCCESS && pkt.revision == 7);

    std::vector<u32> chunk(256, 3u), chunk_out;
    chunk[10] = 49u;
    std::vector<u8> rle;
    assert(ChunkPaletteRleCodec::EncodeChunk(chunk, rle) == ErrorCode::SUCCESS);
    assert(ChunkPaletteRleCodec::DecodeChunk(rle, 256, chunk_out) == ErrorCode::SUCCESS && chunk_out == chunk);

    // Observability: Branch ForkTree + ThreeWayMerger (clean & conflict)
    WorldRuntime base_rt(WorldAddress{7, 1});
    const PersistentIdentity e1{1};
    assert(base_rt.CreateEntity(e1).Succeeded());
    assert(base_rt.RegisterRule(1, [&](const ActionSnapshot&) {
        ActionEvaluation ev;
        ev.state = ActionState::COMPLETED;
        ev.mutations.push_back({e1, 1, MutationOp::SET, PropertyValue(i64{10})});
        return ev;
    }) == ErrorCode::SUCCESS);
    assert(base_rt.SubmitAction(ActionRequest{WorldAddress{7, 1}, e1, e1, 1}).Succeeded());
    const auto base_cp = base_rt.ExportCheckpoint();

    WorldBranchForkTree ftree;
    assert(ftree.InitTrunk(base_rt) == ErrorCode::SUCCESS);
    assert(ftree.ForkBranch(base_rt, 2, 100) == ErrorCode::SUCCESS);

    WorldCheckpoint branch_base_cp;
    assert(base_rt.ExportCheckpointForBranch(WorldAddress{7, 2}, &branch_base_cp) == ErrorCode::SUCCESS);
    WorldRuntime trunk_rt(WorldAddress{7, 1}), branch_rt(WorldAddress{7, 2});
    assert(trunk_rt.RestoreCheckpoint(base_cp) == ErrorCode::SUCCESS &&
           branch_rt.RestoreCheckpoint(branch_base_cp) == ErrorCode::SUCCESS);
    assert(trunk_rt.RegisterRule(2, [&](const ActionSnapshot&) {
        ActionEvaluation ev; ev.state = ActionState::COMPLETED;
        ev.mutations.push_back({e1, 1, MutationOp::SET, PropertyValue(i64{15})});
        return ev;
    }) == ErrorCode::SUCCESS);
    assert(branch_rt.RegisterRule(3, [&](const ActionSnapshot&) {
        ActionEvaluation ev; ev.state = ActionState::COMPLETED;
        ev.mutations.push_back({e1, 1, MutationOp::SET, PropertyValue(i64{18})});
        return ev;
    }) == ErrorCode::SUCCESS);
    assert(trunk_rt.SubmitAction(ActionRequest{WorldAddress{7, 1}, e1, e1, 2}).Succeeded());
    assert(branch_rt.SubmitAction(ActionRequest{WorldAddress{7, 2}, e1, e1, 3}).Succeeded());
    assert(ftree.SyncBranchHead(branch_rt) == ErrorCode::SUCCESS);

    WorldMergeOptions merge_opts;
    merge_opts.monoid_add_fields.insert(1);
    const auto clean_merge = WorldThreeWayMerger::MergeCheckpoints(
        base_cp, trunk_rt.ExportCheckpoint(), branch_rt.ExportCheckpoint(), merge_opts);
    assert(clean_merge.status == SemanticMergeStatus::SUCCESS &&
           std::get<i64>(clean_merge.merged_checkpoint->entities.at(e1).fields.at(1).StorageValue()) == 23);

    const auto conflict_merge = WorldThreeWayMerger::MergeCheckpoints(
        base_cp, trunk_rt.ExportCheckpoint(), branch_rt.ExportCheckpoint(), WorldMergeOptions{});
    assert(conflict_merge.status == SemanticMergeStatus::CONFLICT);
}

} // namespace

int main() {
    TestKernelRuntimeConvergenceAndWal();
    TestDriversSensoryNarrativeExternalObservability();
    std::cout << "ALL P0 RUNTIME OPERATOR INTEGRATION TESTS PASSED!\n";
    return 0;
}
