#include <worldloom/core/json.hpp>
#include <worldloom/core/value.hpp>
#include <worldloom/driver/partitioned_spatial_field.hpp>
#include <worldloom/external/world_http_ws_server.hpp>
#include <worldloom/external/world_stream_protocol.hpp>
#include <worldloom/observability/three_way_merge.hpp>
#include <worldloom/package/definition_runtime.hpp>
#include <worldloom/package/extension_toolchain.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <cassert>
#include <cstdint>
#include <filesystem>
#include <iostream>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

using namespace worldloom::core;
using namespace worldloom::driver;
using namespace worldloom::external;
using namespace worldloom::kernel;
using namespace worldloom::observability;
using namespace worldloom::package;

namespace {

int g_checks = 0;
int g_failures = 0;

void Check(bool cond, const char* msg) {
    ++g_checks;
    if (!cond) {
        ++g_failures;
        std::cerr << "[FAIL] " << msg << "\n";
    }
}

void Require(bool cond, const char* msg) {
    Check(cond, msg);
    if (!cond) {
        std::cerr << "[ABORT] Required check failed: " << msg << "\n";
        std::exit(1);
    }
}

// Partition adapter connecting PartitionedSpatialField directly to WorldAoiStreamEngine
class SpatialFieldStreamAdapter {
public:
    explicit SpatialFieldStreamAdapter(PartitionedSpatialField& field) : field_(field) {}

    [[nodiscard]] bool Is3D() const noexcept { return field_.Is3D(); }

    [[nodiscard]] std::array<i32, 3> PartitionCoordForPos3(f32 x, f32 y, f32 z) const noexcept {
        const auto c = field_.WorldToPartition(
            static_cast<i32>(std::floor(x)),
            static_cast<i32>(std::floor(y)),
            field_.Is3D() ? static_cast<i32>(std::floor(z)) : 0);
        return {c.cx, c.cy, c.cz};
    }

    [[nodiscard]] bool ExtractPartitionFlatLayers(
        i32 cx, i32 cy, i32 cz,
        u64& out_rev,
        std::array<std::vector<u32>, 4>& out_flat,
        u8& out_mask
    ) {
        const auto& rec = field_.EnsurePartition({cx, cy, cz});
        out_rev = rec.revision;
        out_mask = 0;
        const usize n = field_.CellsPerPartition();
        for (usize l = 0; l < 4u; ++l) {
            out_flat[l].resize(n);
            bool any_nonzero = false;
            for (usize i = 0; i < n; ++i) {
                const u32 v = rec.layers[l].Get(i);
                out_flat[l][i] = v;
                if (v != 0u) any_nonzero = true;
            }
            if (any_nonzero || l == 0u) out_mask |= static_cast<u8>(1u << l);
        }
        return true;
    }

    [[nodiscard]] u64 PartitionRevision3(i32 cx, i32 cy, i32 cz) const noexcept {
        const auto* rec = field_.FindPartition({cx, cy, cz});
        return rec ? rec->revision : 0u;
    }

    template <typename Visitor>
    [[nodiscard]] bool VisitPartitionEditsSince(
        i32 cx, i32 cy, i32 cz, u64 since_rev, u64& out_rev, Visitor&& visit
    ) const {
        const auto* rec = field_.FindPartition({cx, cy, cz});
        if (!rec) return false;
        out_rev = rec->revision;
        std::vector<SpatialCellEdit> edits;
        if (!rec->CollectEditsSince(since_rev, edits)) return false;
        for (const auto& e : edits) {
            visit(static_cast<u16>(e.linear_index), static_cast<u8>(e.layer), e.value);
        }
        return true;
    }

private:
    PartitionedSpatialField& field_;
};

// ============================================================================
// Suite 1: PartitionedSpatialField 3D/2D Palette, Lifecycle, Edit History & Bridges
// ============================================================================

void TestPartitionPaletteEncoding() {
    PaletteLayerStorage full(256, 0);
    for (u32 i = 1; i < 256; ++i) static_cast<void>(full.Set(i, i));
    Require(full.Set(0, 255) && full.Set(255, 0), "swap first and last palette values");
    full.CompactPalette();
    Check(full.Mode() == PaletteStorageMode::PALETTE_8 && full.PaletteSize() == 256 &&
          full.Get(0) == 255 && full.Get(255) == 0, "all 256 palette indices survive reordering");
    Require(full.Set(120, 0), "remove a middle palette value");
    full.CompactPalette();
    Check(full.PaletteSize() == 255 && !full.MayContain(120) && full.Get(119) == 119 &&
          full.Get(120) == 0 && full.Get(121) == 121, "compaction only removes unused values");
    Check(full.Set(120, 500) && full.Mode() == PaletteStorageMode::PALETTE_8 && full.Get(120) == 500,
          "reclaimed palette slot accepts a new value without widening");

    // The first palette entry recurs after two other runs. Both its value and the first run span two varint bytes.
    std::vector<u32> cells(130, 300);
    cells.insert(cells.end(), {9, 9, 9, 300, 0, 300});
    const std::vector<u8> expected{
        0x34, 0x50, 0x4c, 0x57, 0x88, 0x01, 0x03, 0xac, 0x02, 0x09, 0x00, 0x00, 0x82,
        0x01, 0x01, 0x03, 0x00, 0x01, 0x02, 0x01, 0x00, 0x01, 0xb5, 0x96, 0x22, 0x83};
    std::vector<u8> wire;
    Check(PartitionPaletteRleCodec::EncodePartition(cells, wire) == ErrorCode::SUCCESS && wire == expected,
          "partition packet preserves palette order, run lengths and CRC");
    SpatialPartitionRecord record;
    record.coord = {-2, 1, 3};
    record.revision = 7;
    record.modified_from_procedural = true;
    for (auto& layer : record.layers) layer.Init(cells.size(), 0);
    record.layers[0].LoadFromFlat(cells);
    record.layers[3].Init(cells.size(), 17);
    const std::string blob = "QlNMV/7///8BAAAAAwAAAAcAAAAAAAAAAQmIAQOsAgkAAIIBAQMAAQIBAAGIAQERAIgBUtqQCg==";
    Check(EncodeSpatialPartitionBlobBase64(record) == blob, "persisted multilayer partition is byte-identical");
    SpatialPartitionRecord restored;
    Require(DecodeSpatialPartitionBlobBase64(blob, cells.size(), restored), "restore mixed and uniform layers");
    std::vector<u32> flat;
    restored.layers[0].MaterializeFlat(flat);
    Check(flat == cells && restored.layers[1].IsAllZero() && restored.layers[2].IsAllZero() &&
          restored.layers[3].Get(135) == 17, "all layers retain their original cells");
}

void TestChunkedVoxelFieldAndOperators() {
    // 1. Bijective PartitionId <-> SpatialPartitionCoord3D mapping across negative coordinates
    const SpatialPartitionCoord3D neg_c{-123, -7, 456};
    const PartitionId pid = SpatialPartitionCoordToId(neg_c);
    const auto dec_c = PartitionIdToSpatialCoord(pid);
    Check(pid != 0ULL && dec_c.has_value() && *dec_c == neg_c,
          "P3-Chunk: SpatialPartitionCoordToId roundtrip for negative coordinates");
    Check(!PartitionIdToSpatialCoord(42ULL).has_value(),
          "P3-Chunk: PartitionId without bit 63 is rejected cleanly");

    // 2. Uniform storage -> PALETTE_8 -> CompactPalette -> DIRECT_32 -> Blob roundtrip
    PartitionedSpatialField field3d(16, 16, 16);
    field3d.SetGenerator([](SpatialPartitionCoord3D, SpatialPartitionRecord& rec) {
        rec.layers[static_cast<usize>(SpatialFieldLayer::LAYER_0)].Init(rec.layers[0].CellCount(), 1u);
    });
    const auto& gen_c = field3d.EnsurePartition({-1, 0, -1});
    Check(gen_c.layers[0].Mode() == PaletteStorageMode::UNIFORM &&
          gen_c.layers[0].IndexByteFootprint() == 0u &&
          field3d.GetCell(-16, 3, -16, SpatialFieldLayer::LAYER_0) == 1u,
          "P3-Chunk: Procedural uniform partition uses 0 index bytes and handles negative coordinates");

    Check(field3d.SetCell(-16, 3, -16, SpatialFieldLayer::LAYER_0, 9u, true),
          "P3-Chunk: SetCell updates voxel and promotes to PALETTE_8");
    const auto* mut_c = field3d.FindPartition({-1, 0, -1});
    Require(mut_c != nullptr, "modified chunk loaded");
    Check(mut_c->layers[0].Mode() == PaletteStorageMode::PALETTE_8 &&
          mut_c->modified_from_procedural &&
          mut_c->revision == 2u &&
          mut_c->dirty_border_faces != 0u,
          "P3-Chunk: Mutation sets dirty flag, border face mask, and increments revision");
    Check(field3d.GetCell(-16, 3, -16, SpatialFieldLayer::LAYER_0) == 9u,
          "P3-Chunk: GetCell reflects mutated block");

    auto& nbr_c = field3d.EnsurePartition({-2, 0, -1});
    nbr_c.active_simulation = false;
    nbr_c.state = SpatialPartitionLifecycleState::SLEEPING;
    Check(field3d.SetCell(-16, 3, -15, SpatialFieldLayer::LAYER_0, 11u, true),
          "P3-Chunk: Second border edit wakes adjacent sleeping chunk");
    Check(nbr_c.active_simulation && nbr_c.state != SpatialPartitionLifecycleState::SLEEPING,
          "P3-Chunk: Border-adjacent sleeping chunk woke on edge edit");

    const std::string blob_b64 = EncodeSpatialPartitionBlobBase64(*mut_c);
    Check(!blob_b64.empty() && ValidUtf8(blob_b64),
          "P3-Chunk: EncodeSpatialPartitionBlobBase64 emits strict ASCII/UTF-8");
    SpatialPartitionRecord decoded_rec;
    Check(DecodeSpatialPartitionBlobBase64(blob_b64, field3d.CellsPerPartition(), decoded_rec) &&
          decoded_rec.coord == mut_c->coord &&
          decoded_rec.revision == mut_c->revision &&
          decoded_rec.layers[0].Get(field3d.LinearIndex(0, 3, 1)) == 11u,
          "P3-Chunk: DecodeSpatialPartitionBlobBase64 restores partition coordinates, revision, and layers");

    PaletteLayerStorage pal(512u, 1u);
    Check(pal.Set(5u, 42u) && pal.Mode() == PaletteStorageMode::PALETTE_8,
          "P3-Chunk: Palette promotes UNIFORM -> PALETTE_8");
    Check(pal.Set(5u, 1u), "P3-Chunk: Reset cell back to fill");
    pal.CompactPalette();
    Check(pal.Mode() == PaletteStorageMode::UNIFORM && pal.IndexByteFootprint() == 0u,
          "P3-Chunk: CompactPalette demotes PALETTE_8 -> UNIFORM cleanly");
    for (u32 i = 0; i < 300u; ++i) static_cast<void>(pal.Set(i, i + 10u));
    Check(pal.Mode() == PaletteStorageMode::DIRECT_32 && pal.Get(299u) == 309u,
          "P3-Chunk: >256 distinct block IDs promote PALETTE_8 -> DIRECT_32 cleanly");
    pal.CompactPalette();
    Check(pal.Mode() == PaletteStorageMode::DIRECT_32 && pal.Get(299u) == 309u,
          "P3-Chunk: a layer with more than 256 live values retains direct storage");
    for (u32 i = 0; i < 45u; ++i) static_cast<void>(pal.Set(i, 1u));
    pal.CompactPalette();
    Check(pal.Mode() == PaletteStorageMode::PALETTE_8 && pal.PaletteSize() == 256 &&
          pal.Get(44u) == 1u && pal.Get(45u) == 55u && pal.Get(299u) == 309u,
          "P3-Chunk: a direct layer compacts back to exactly 256 palette entries");

    PartitionedSpatialField hist_field(8, 8, 8);
    static_cast<void>(hist_field.SetCell(1, 1, 1, SpatialFieldLayer::LAYER_0, 2u, true));
    static_cast<void>(hist_field.SetCell(2, 1, 1, SpatialFieldLayer::LAYER_0, 3u, true));
    std::vector<SpatialCellEdit> e_a, e_b;
    const auto* hc = hist_field.FindPartition({0, 0, 0});
    Require(hc != nullptr, "hist chunk exists");
    Check(hc->CollectEditsSince(1u, e_a) && e_a.size() == 2u,
          "P3-Chunk: Client acked rev 1 receives both rev 2 and rev 3 edits");
    Check(hc->CollectEditsSince(2u, e_b) && e_b.size() == 1u && e_b[0].value == 3u,
          "P3-Chunk: Client acked rev 2 receives only rev 3 edit");
    for (u32 i = 0; i < 160u; ++i) {
        static_cast<void>(hist_field.SetCell(static_cast<i32>(i & 7u), static_cast<i32>((i >> 3) & 7u), 0,
            SpatialFieldLayer::LAYER_0, 50u + i, true));
    }
    Check(!hc->CollectEditsSince(1u, e_a),
          "P3-Chunk: Rolled edit history triggers false so client falls back to full chunk sync");
    Check(hc->CollectEditsSince(hc->revision - 5u, e_b) && !e_b.empty(),
          "P3-Chunk: Client within retained window still receives incremental edits");

    PartitionedSpatialField stream_f(8, 8, 8);
    stream_f.AdvanceTickCounter(1);
    const auto wdiff1 = stream_f.UpdateObserverWindow(1u, {0, 0, 0}, 1, 0);
    Check(wdiff1.enter_partitions.size() == 9u && stream_f.LoadedPartitionCount() == 9u,
          "P3-Chunk: Observer window pins and loads 3x1x3 chunks");
    stream_f.AdvanceTickCounter(5);
    static_cast<void>(stream_f.EnsurePartition({20, 0, 20}));
    static_cast<void>(stream_f.SetCell(80, 2, 80, SpatialFieldLayer::LAYER_0, 12u, true));
    const usize evicted = stream_f.EvictUnpinnedCleanPartitions(9u);
    Check(evicted == 1u && stream_f.FindPartition({20, 0, 20}) == nullptr &&
          stream_f.FindPartition({10, 0, 10}) != nullptr && stream_f.FindPartition({0, 0, 0}) != nullptr,
          "P3-Chunk: EvictUnpinnedCleanPartitions evicts clean unpinned chunk while retaining pinned and dirty chunks");
    stream_f.RemoveObserver(1u);
    Check(stream_f.EvictUnpinnedCleanPartitions(0u) == 9u && stream_f.LoadedPartitionCount() == 1u,
          "P3-Chunk: Removing observer unpins window chunks for clean eviction");

    PartitionedSpatialFluidBridge fluid(true);
    fluid.RegisterFluidType({1u, 8u, 1u, 1u, false});
    fluid.SetFluid(2, 2, 2, 1u, 8u);
    std::vector<VoxelFluidKey> fkeys{{2, 2, 2}};
    stream_f.SyncFromFluidSolver(fluid, fkeys);
    Check(UnpackFluidId(stream_f.PeekCell(2, 2, 2, SpatialFieldLayer::LAYER_2)) == 1u &&
          UnpackFluidLevel(stream_f.PeekCell(2, 2, 2, SpatialFieldLayer::LAYER_2)) == 8u,
          "P3-Chunk: SyncFromFluidSolver stores fluid ID and level in LAYER_2");
    const auto samp3 = stream_f.MakeSampler3D();
    Check(samp3(2, 2, 2).solidity == VoxelSolidity::FLUID,
          "P3-Chunk: MakeSampler3D classifies fluid cell cleanly for SweptAABB3D");

    static_cast<void>(stream_f.SetCell(4, 0, 4, SpatialFieldLayer::LAYER_0, 1u, true));
    const auto mv3 = PartitionedSpatialCollisionBridge::MoveAndSlide({4.5f, 2.5f, 4.5f}, {0.35f, 0.9f, 0.35f}, {0.0f, -20.0f, 0.0f}, 0.2f, samp3);
    Check(mv3.on_ground && mv3.new_pos.y >= 1.9f,
          "P3-Chunk: SweptAABB3D lands on foreground block in PartitionedSpatialField");
    const auto hit3 = PartitionedSpatialField::CastSegment3D({4.5f, 2.5f, 4.5f}, {4.5f, -1.0f, 4.5f},
        [&](i32 x, i32 y, i32 z) { return stream_f.PeekCell(x, y, z, SpatialFieldLayer::LAYER_0) != 0u; });
    Check(hit3.hit && hit3.cell_x == 4 && hit3.cell_y == 0 && hit3.cell_z == 4,
          "P3-Chunk: CastSegment3D hits exact solid block");

    PartitionedSpatialField field2d(16, 16, 1);
    Check(!field2d.Is3D() && field2d.SetCell(-2, 0, 99, SpatialFieldLayer::LAYER_0, 5u, true) &&
          field2d.PeekCell(-2, 0, 0, SpatialFieldLayer::LAYER_0) == 5u,
          "P3-Chunk: 2D PartitionedSpatialField projects Z to slice 0 and works with SweptAABB2D");
    const auto samp2 = field2d.MakeSampler2D();
    const auto mv2 = SweptAABB2D::MoveAndSlide({-1.5f, 2.2f}, {0.3f, 0.8f}, {0.0f, -15.0f}, 0.2f, samp2);
    Check(mv2.on_ground && mv2.new_pos.y >= 1.8f,
          "P3-Chunk: SweptAABB2D collides against 2D foreground tile");
}

// ============================================================================
// Suite 2: Three-Way Merge and Delivery Frames
// ============================================================================

void TestChunkMergeAndDeliveryFrames() {
    using namespace GenericWorldFields;
    // Verify 3-way checkpoint merge on independent chunk entities
    WorldRuntime rt({400, 1}, 1, 0, 1, 1, BuildGenericWorldRelationOptions("p3.merge"));
    Require(rt.CreateEntity({10}, {
        {kClassTag, PropertyValue(std::string("world_authority"))},
        {kAlive, PropertyValue(true)},
        {kSeedText, PropertyValue(std::string("20261127"))},
        {kSeedU64, PropertyValue(i64{20261127})},
    }).Succeeded(), "create world authority");
    const WorldCheckpoint base_cp = rt.ExportCheckpoint();

    WorldForkSeed fseed;
    Require(rt.CaptureForkSeed(&fseed) == ErrorCode::SUCCESS, "capture fork seed");
    std::unique_ptr<WorldRuntime> branch_rt;
    Require(rt.CloneForBranch({400, 2}, fseed, &branch_rt) == ErrorCode::SUCCESS && branch_rt != nullptr, "clone branch");

    PartitionedSpatialField tf(16, 96, 16), bf(16, 96, 16);
    static_cast<void>(tf.SetCell(2, 40, 2, SpatialFieldLayer::LAYER_0, 25u, true));
    static_cast<void>(bf.SetCell(20, 40, 2, SpatialFieldLayer::LAYER_0, 18u, true));
    const auto* trec = tf.FindPartition({0, 0, 0});
    const auto* brec = bf.FindPartition({1, 0, 0});
    Require(trec != nullptr && brec != nullptr, "chunk records ready");

    Require(rt.CreateEntityInPartition(SpatialPartitionCoordToId({0, 0, 0}), {1001}, {
        {kClassTag, PropertyValue(std::string("chunk"))},
        {kAlive, PropertyValue(true)},
        {kChunkCx, PropertyValue(i64{0})},
        {kChunkCy, PropertyValue(i64{0})},
        {kChunkCz, PropertyValue(i64{0})},
        {kChunkRev, PropertyValue(static_cast<i64>(trec->revision))},
        {kChunkBlobB64, PropertyValue(EncodeSpatialPartitionBlobBase64(*trec))},
    }).Succeeded(), "trunk chunk entity");
    Require(branch_rt->CreateEntityInPartition(SpatialPartitionCoordToId({1, 0, 0}), {2001}, {
        {kClassTag, PropertyValue(std::string("chunk"))},
        {kAlive, PropertyValue(true)},
        {kChunkCx, PropertyValue(i64{1})},
        {kChunkCy, PropertyValue(i64{0})},
        {kChunkCz, PropertyValue(i64{0})},
        {kChunkRev, PropertyValue(static_cast<i64>(brec->revision))},
        {kChunkBlobB64, PropertyValue(EncodeSpatialPartitionBlobBase64(*brec))},
    }).Succeeded(), "branch chunk entity");

    const auto merged = WorldThreeWayMerger::MergeCheckpoints(base_cp, rt.ExportCheckpoint(), branch_rt->ExportCheckpoint());
    Check(merged.status == SemanticMergeStatus::SUCCESS && merged.merged_checkpoint.has_value(),
          "P3-PureData: WorldThreeWayMerger merges independent trunk & branch chunk checkpoints cleanly");
    // Spec 26 WLST new opcodes (0x07 SERVER_POSE_SNAPSHOT & 0x85 CLIENT_DELIVERY_ACK) codec roundtrip
    {
        WorldStreamPoseSnapshot ps;
        ps.server_tick = 1234;
        ps.world_revision = 56;
        ps.poses.push_back({42u, 99u, 1.5f, 40.25f, -3.5f, 2.0f, -0.5f, 1.0f, 1.2f, -0.3f, 0x01u});
        std::vector<u8> pbytes;
        Require(WorldStreamCodec::EncodeServerPoseSnapshot(ps, pbytes) == ErrorCode::SUCCESS, "encode 0x07");
        WorldStreamFrameType pft{};
        WorldStreamPoseSnapshot ps_out;
        Check(WorldStreamCodec::PeekFrameType(pbytes, pft) == ErrorCode::SUCCESS &&
              pft == WorldStreamFrameType::SERVER_POSE_SNAPSHOT &&
              WorldStreamCodec::DecodeServerPoseSnapshot(pbytes, ps_out) == ErrorCode::SUCCESS &&
              ps_out == ps,
              "P3-Wire: SERVER_POSE_SNAPSHOT (0x07) roundtrip matches exactly");

        WorldStreamDeliveryAck dack{2u, 1u, 88u, 19u, 56u, "sub-ws-1", "del-88"};
        std::vector<u8> abytes;
        Require(WorldStreamCodec::EncodeClientDeliveryAck(dack, abytes) == ErrorCode::SUCCESS, "encode 0x85");
        WorldStreamFrameType aft{};
        WorldStreamDeliveryAck dack_out;
        Check(WorldStreamCodec::PeekFrameType(abytes, aft) == ErrorCode::SUCCESS &&
              aft == WorldStreamFrameType::CLIENT_DELIVERY_ACK &&
              WorldStreamCodec::DecodeClientDeliveryAck(abytes, dack_out) == ErrorCode::SUCCESS &&
              dack_out == dack,
              "P3-Wire: CLIENT_DELIVERY_ACK (0x85) roundtrip matches exactly");
    }
}

// ============================================================================
// Suite 3: RFC 6455 Binary WebSocket (0x2) + "WLST" AOI Streaming Isolation
// ============================================================================

void TestBinaryWebSocketAndWlbwAoiStreaming() {
    WorldStreamServerHello sh{true, 16, 16, 16, 20, 42, 7, 15, 0, "p3", "main"};
    std::vector<u8> wire_hello;
    Check(WorldStreamCodec::EncodeServerHello(sh, wire_hello) == ErrorCode::SUCCESS,
          "P3-Wire: EncodeServerHello succeeds");
    wire_hello.back() ^= 0x5Au;
    WorldStreamFrameType peeked{};
    Check(WorldStreamCodec::PeekFrameType(wire_hello, peeked) == ErrorCode::ERR_WAL_CRC_MISMATCH,
          "P3-Wire: Corrupted WLST frame rejected with ERR_WAL_CRC_MISMATCH");

    // Lightweight native WorldRuntime RELATIONS + PartitionedSpatialField + WorldAoiStreamEngine
    WorldAoiSchemaConfig aoi_cfg{};
    aoi_cfg.field_entity_kind = 1;
    aoi_cfg.field_alive = 2;
    aoi_cfg.field_pos_x = 10;
    aoi_cfg.field_pos_y = 11;
    aoi_cfg.field_pos_z = 12;
    aoi_cfg.rel_type_contains = GenericWorldRelations::kRelContains.type_id;

    WorldRuntime rt({300, 1}, 1, 0, 1, 1, BuildGenericWorldRelationOptions("p3.wire"));
    PartitionedSpatialField field(16, 16, 16);
    static_cast<void>(field.SetCell(2, 0, 2, SpatialFieldLayer::LAYER_0, 15u, true));
    static_cast<void>(field.SetCell(400, 0, 400, SpatialFieldLayer::LAYER_0, 25u, true));

    const auto alice = rt.CreateEntity({101}, {
        {1, PropertyValue(i64{1})}, {2, PropertyValue(true)},
        {10, PropertyValue(2.5)}, {11, PropertyValue(2.0)}, {12, PropertyValue(2.5)},
    }).identity;
    const auto bob = rt.CreateEntity({102}, {
        {1, PropertyValue(i64{1})}, {2, PropertyValue(true)},
        {10, PropertyValue(402.5)}, {11, PropertyValue(2.0)}, {12, PropertyValue(402.5)},
    }).identity;
    const auto alice_item = rt.CreateEntity({103}, {
        {1, PropertyValue(i64{3})}, {2, PropertyValue(true)},
    }).identity;
    const auto bob_mob = rt.CreateEntity({104}, {
        {1, PropertyValue(i64{4})}, {2, PropertyValue(true)},
        {10, PropertyValue(405.0)}, {11, PropertyValue(2.0)}, {12, PropertyValue(402.5)},
    }).identity;
    Require(alice.IsValid() && bob.IsValid() && alice_item.IsValid() && bob_mob.IsValid(), "wire test entities");

    // Attach alice_item to alice via 1-hop kRelContains relation, and add simple move rule
    Require(rt.RegisterRule(9001, [](const ActionSnapshot& snap) {
        ActionEvaluation ev;
        ev.state = ActionState::COMPLETED;
        RelationFactSpec spec;
        spec.type = GenericWorldRelations::kRelContains;
        spec.endpoints = {
            RelationEndpoint{GenericWorldRelations::kRoleSrc, snap.request.actor},
            RelationEndpoint{GenericWorldRelations::kRoleDst, snap.request.target},
        };
        spec.attributes[1u] = PropertyValue(i64{0});
        RelationEffect eff;
        eff.kind = RelationEffectKind::CREATE;
        eff.spec = spec;
        ev.relation_effects.push_back(std::move(eff));
        return ev;
    }, RuleImplementationSource{"p3.wire.attach", 1, 9001}) == ErrorCode::SUCCESS, "register attach rule");
    Require(rt.RegisterRule(9002, [](const ActionSnapshot& snap) {
        ActionEvaluation ev;
        ev.state = ActionState::COMPLETED;
        const double cur_x = [&]() {
            const auto v = snap.ReadField(snap.request.actor, 10);
            return (v && std::holds_alternative<double>(v->StorageValue())) ? std::get<double>(v->StorageValue()) : 0.0;
        }();
        ev.mutations.push_back({snap.request.actor, 10, MutationOp::SET, PropertyValue(cur_x + 20.0)});
        return ev;
    }, RuleImplementationSource{"p3.wire.move", 1, 9002}) == ErrorCode::SUCCESS, "register move rule");
    Require(rt.SubmitAction({{300, 1}, alice, alice_item, 9001}).Succeeded(), "attach alice_item to alice");

    RelationCsrGraph csr;
    Require(csr.BuildFromSnapshot(rt.Snapshot()), "build CSR for wire AOI");

    WorldHttpWsServer server;
    WorldAoiStreamEngine aoi_engine;
    SpatialFieldStreamAdapter adapter(field);
    std::mutex srv_mtx;
    std::map<u64, PersistentIdentity> conn_to_pid;

    server.SetWsHandlers(
        [](std::uint64_t, std::string_view) {},
        [](std::uint64_t, std::string_view) {},
        [&](std::uint64_t cid) {
            std::lock_guard<std::mutex> lk(srv_mtx);
            aoi_engine.RemoveClient(cid);
            conn_to_pid.erase(cid);
        });

    server.SetWsBinaryHandler([&](std::uint64_t cid, std::span<const std::uint8_t> payload) {
        WorldStreamFrameType ft{};
        if (WorldStreamCodec::PeekFrameType(payload, ft) != ErrorCode::SUCCESS) return;
        std::lock_guard<std::mutex> lk(srv_mtx);
        if (ft == WorldStreamFrameType::CLIENT_HELLO_SUBSCRIBE) {
            WorldStreamClientHello sub;
            if (WorldStreamCodec::DecodeClientHelloSubscribe(payload, sub) != ErrorCode::SUCCESS) return;
            const PersistentIdentity pid = (sub.participant_name == "Bob") ? bob : alice;
            conn_to_pid[cid] = pid;
            const auto snap = rt.Snapshot();
            const f32 px = static_cast<f32>(std::get<double>(snap.ReadField(pid, 10)->StorageValue()));
            const f32 py = static_cast<f32>(std::get<double>(snap.ReadField(pid, 11)->StorageValue()));
            const f32 pz = static_cast<f32>(std::get<double>(snap.ReadField(pid, 12)->StorageValue()));
            aoi_engine.RegisterClient(cid, pid.value, px, py, pz, sub.view_radius_xz, sub.view_radius_y);

            const WorldStreamServerHello hello{
                true, 16, 16, 16, 20, pid.value, rt.GetRevision(), rt.GetWorldTime(), 0, "p3", "main"
            };
            std::vector<u8> hello_bytes;
            if (WorldStreamCodec::EncodeServerHello(hello, hello_bytes) == ErrorCode::SUCCESS) {
                static_cast<void>(server.SendBinaryToClient(cid, hello_bytes));
            }
            for (const auto& f : aoi_engine.BuildTickFramesForClient(cid, snap, csr, adapter, aoi_cfg)) {
                static_cast<void>(server.SendBinaryToClient(cid, f));
            }
        } else if (ft == WorldStreamFrameType::CLIENT_INPUT_CMD) {
            WorldStreamClientInput cmd;
            if (WorldStreamCodec::DecodeClientInputCmd(payload, cmd) != ErrorCode::SUCCESS) return;
            const auto pit = conn_to_pid.find(cid);
            if (pit == conn_to_pid.end()) return;
            static_cast<void>(rt.SubmitAction({{300, 1}, pit->second, pit->second, 9002}));
            const auto snap = rt.Snapshot();
            static_cast<void>(csr.BuildFromSnapshot(snap));
            const f32 px = static_cast<f32>(std::get<double>(snap.ReadField(pit->second, 10)->StorageValue()));
            const f32 py = static_cast<f32>(std::get<double>(snap.ReadField(pit->second, 11)->StorageValue()));
            const f32 pz = static_cast<f32>(std::get<double>(snap.ReadField(pit->second, 12)->StorageValue()));
            aoi_engine.UpdateClientObserver(cid, px, py, pz);
            aoi_engine.SetClientAckedInputSeq(cid, cmd.input_seq);
            for (const auto& f : aoi_engine.BuildTickFramesForClient(cid, snap, csr, adapter, aoi_cfg)) {
                static_cast<void>(server.SendBinaryToClient(cid, f));
            }
        } else if (ft == WorldStreamFrameType::CLIENT_SPATIAL_ACTION) {
            WorldStreamSpatialAction act;
            if (WorldStreamCodec::DecodeClientSpatialAction(payload, act) != ErrorCode::SUCCESS) return;
            static_cast<void>(field.SetCell(act.cell_x, act.cell_y, act.cell_z,
                static_cast<SpatialFieldLayer>(act.layer), act.material_or_item_id, true));
            const auto snap = rt.Snapshot();
            for (const auto& [other_cid, _] : conn_to_pid) {
                for (const auto& f : aoi_engine.BuildTickFramesForClient(other_cid, snap, csr, adapter, aoi_cfg)) {
                    static_cast<void>(server.SendBinaryToClient(other_cid, f));
                }
            }
        }
    });

    Require(server.Start("127.0.0.1", 0), "Start loopback HTTP/WS server");
    const u16 port = server.BoundPort();
    Require(port != 0u, "Loopback port assigned");

    WorldHttpWsTestClient c_alice, c_bob;
    Require(c_alice.ConnectWs("127.0.0.1", port, "/ws?world=p3&player=Alice"), "Alice WS connect");
    Require(c_bob.ConnectWs("127.0.0.1", port, "/ws?world=p3&player=Bob"), "Bob WS connect");

    {
        std::vector<u8> sub_a, sub_b;
        static_cast<void>(WorldStreamCodec::EncodeClientHelloSubscribe({"Alice", 1, 0, 1, "p3", "main"}, sub_a));
        static_cast<void>(WorldStreamCodec::EncodeClientHelloSubscribe({"Bob", 1, 0, 1, "p3", "main"}, sub_b));
        Require(c_alice.SendWsBinary(sub_a), "Alice sends binary SUBSCRIBE");
        Require(c_bob.SendWsBinary(sub_b), "Bob sends binary SUBSCRIBE");
    }

    auto collect_frames = [](WorldHttpWsTestClient& cli, int expected_min, int timeout_ms = 2000) {
        std::vector<std::vector<u8>> out;
        for (int i = 0; i < expected_min; ++i) {
            std::vector<u8> msg;
            if (!cli.ReceiveWsBinary(msg, timeout_ms)) break;
            out.push_back(std::move(msg));
        }
        return out;
    };

    const auto a_init = collect_frames(c_alice, 3);
    const auto b_init = collect_frames(c_bob, 3);
    Check(a_init.size() == 3u && b_init.size() == 3u,
          "P3-Wire: Both clients receive SERVER_HELLO + PARTITION_FULL_BATCH + ENTITY_DELTA_BATCH over binary WS (0x2)");

    bool alice_got_hello = false, alice_got_chunks = false;
    bool alice_sees_self = false, alice_sees_item = false, alice_sees_bob = false, alice_sees_bob_mob = false;
    for (const auto& f : a_init) {
        WorldStreamFrameType ft{};
        if (WorldStreamCodec::PeekFrameType(f, ft) != ErrorCode::SUCCESS) continue;
        if (ft == WorldStreamFrameType::SERVER_HELLO) {
            WorldStreamServerHello h;
            alice_got_hello = (WorldStreamCodec::DecodeServerHello(f, h) == ErrorCode::SUCCESS &&
                               h.participant_entity_id == alice.value && h.world_id == "p3");
        } else if (ft == WorldStreamFrameType::PARTITION_FULL_BATCH) {
            std::vector<WorldStreamPartitionFull> chks;
            if (WorldStreamCodec::DecodePartitionFullBatch(f, chks) == ErrorCode::SUCCESS && chks.size() == 9u) {
                for (const auto& c : chks) {
                    if (c.cx == 0 && c.cy == 0 && c.cz == 0) {
                        std::vector<u32> flat;
                        if (ChunkPaletteRleCodec::DecodeChunk(c.encoded_layers[0], 4096u, flat) == ErrorCode::SUCCESS &&
                            flat[field.LinearIndex(2, 0, 2)] == 15u) {
                            alice_got_chunks = true;
                        }
                    }
                }
            }
        } else if (ft == WorldStreamFrameType::ENTITY_DELTA_BATCH) {
            WorldStreamEntityDelta d;
            if (WorldStreamCodec::DecodeEntityDeltaBatch(f, d) == ErrorCode::SUCCESS) {
                for (const u64 eid : d.enter_entities) {
                    if (eid == alice.value) alice_sees_self = true;
                    if (eid == alice_item.value) alice_sees_item = true;
                    if (eid == bob.value) alice_sees_bob = true;
                    if (eid == bob_mob.value) alice_sees_bob_mob = true;
                }
            }
        }
    }
    Check(alice_got_hello && alice_got_chunks,
          "P3-Wire: Alice decodes SERVER_HELLO and 9 WLC4-compressed AOI chunks cleanly");
    Check(alice_sees_self && alice_sees_item && !alice_sees_bob && !alice_sees_bob_mob,
          "P3-Wire: Alice AOI includes self + 1-hop CSR item while isolating distant Bob & Bob's mob");

    bool bob_sees_self = false, bob_sees_mob = false, bob_sees_alice_item = false;
    for (const auto& f : b_init) {
        WorldStreamFrameType ft{};
        if (WorldStreamCodec::PeekFrameType(f, ft) == ErrorCode::SUCCESS && ft == WorldStreamFrameType::ENTITY_DELTA_BATCH) {
            WorldStreamEntityDelta d;
            if (WorldStreamCodec::DecodeEntityDeltaBatch(f, d) == ErrorCode::SUCCESS) {
                for (const u64 eid : d.enter_entities) {
                    if (eid == bob.value) bob_sees_self = true;
                    if (eid == bob_mob.value) bob_sees_mob = true;
                    if (eid == alice_item.value) bob_sees_alice_item = true;
                }
            }
        }
    }
    Check(bob_sees_self && bob_sees_mob && !bob_sees_alice_item,
          "P3-Wire: Bob AOI includes self + distant mob while hiding Alice's private inventory item");

    {
        std::vector<u8> vact;
        static_cast<void>(WorldStreamCodec::EncodeClientSpatialAction({2, 3, 3, 3, 0, 0, 42u}, vact));
        Require(c_alice.SendWsBinary(vact), "Alice sends CLIENT_SPATIAL_ACTION");
    }
    std::vector<u8> patch_frame;
    Require(c_alice.ReceiveWsBinary(patch_frame, 2000), "Alice receives PARTITION_CELL_PATCH");
    WorldStreamFrameType pft{};
    std::vector<WorldStreamPartitionPatch> pbatches;
    Check(WorldStreamCodec::PeekFrameType(patch_frame, pft) == ErrorCode::SUCCESS &&
          pft == WorldStreamFrameType::PARTITION_CELL_PATCH &&
          patch_frame.size() < 80u &&
          WorldStreamCodec::DecodePartitionCellPatchBatch(patch_frame, pbatches) == ErrorCode::SUCCESS &&
          pbatches.size() == 1u && pbatches[0].edits.size() == 1u && pbatches[0].edits[0].value == 42u,
          "P3-Wire: Single voxel mutation streams compact PARTITION_CELL_PATCH (< 80 bytes) over binary WS");

    std::vector<u8> unexpected;
    Check(!c_bob.ReceiveWsBinary(unexpected, 80),
          "P3-Wire: Bob outside AOI receives zero chunk patch traffic for Alice's edit");

    {
        std::vector<u8> icmd;
        static_cast<void>(WorldStreamCodec::EncodeClientInputCmd({9u, 100u, 80.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0u, 0u}, icmd));
        Require(c_alice.SendWsBinary(icmd), "Alice sends CLIENT_INPUT_CMD crossing chunk border");
    }
    const auto move_frames = collect_frames(c_alice, 3);
    bool saw_unload = false, saw_new_chunks = false, saw_ack9 = false;
    for (const auto& f : move_frames) {
        WorldStreamFrameType ft{};
        if (WorldStreamCodec::PeekFrameType(f, ft) != ErrorCode::SUCCESS) continue;
        if (ft == WorldStreamFrameType::PARTITION_UNLOAD_BATCH) {
            std::vector<WorldStreamPartitionUnload> ukeys;
            saw_unload = (WorldStreamCodec::DecodePartitionUnloadBatch(f, ukeys) == ErrorCode::SUCCESS && !ukeys.empty());
        } else if (ft == WorldStreamFrameType::PARTITION_FULL_BATCH) {
            std::vector<WorldStreamPartitionFull> nchks;
            saw_new_chunks = (WorldStreamCodec::DecodePartitionFullBatch(f, nchks) == ErrorCode::SUCCESS && !nchks.empty());
        } else if (ft == WorldStreamFrameType::ENTITY_DELTA_BATCH) {
            WorldStreamEntityDelta d;
            if (WorldStreamCodec::DecodeEntityDeltaBatch(f, d) == ErrorCode::SUCCESS && d.acked_input_seq == 9u) {
                saw_ack9 = true;
            }
        }
    }
    Check(saw_unload && saw_new_chunks && saw_ack9,
          "P3-Wire: Crossing chunk border emits PARTITION_UNLOAD_BATCH, new PARTITION_FULL_BATCH, and acked_input_seq==9");

    c_alice.CloseWs();
    c_bob.CloseWs();
    server.Stop();
}

void TestWebSocketSendOrderAndQueueLimit() {
    WorldHttpWsServer server;
    server.SetWsSendQueueBytes(128);
    server.SetWsHandlers([&](std::uint64_t id, std::string_view) {
        assert(server.SendToClient(id, std::to_string(id)));
    }, {}, {});
    assert(server.Start("127.0.0.1", 0));
    WorldHttpWsTestClient first, second;
    const auto connect = [&](WorldHttpWsTestClient& client) {
        assert(client.ConnectWs("127.0.0.1", server.BoundPort()));
        std::string id;
        assert(client.ReceiveWsText(id));
        return std::stoull(id);
    };
    const auto first_id = connect(first), second_id = connect(second);
    const std::vector<std::uint8_t> one{1}, two{2}, over_limit(128, 3);
    assert(server.QueueBinaryToClient(first_id, one));
    assert(server.QueueBinaryToClient(first_id, two));
    assert(server.SendToClient(first_id, "written"));
    std::vector<std::uint8_t> bytes;
    assert(first.ReceiveWsBinary(bytes) && bytes == one);
    assert(first.ReceiveWsBinary(bytes) && bytes == two);
    std::string text;
    assert(first.ReceiveWsText(text) && text == "written");
    assert(!server.QueueBinaryToClient(first_id, over_limit));
    assert(!first.ReceiveWsBinary(bytes));
    assert(server.QueueBinaryToClient(second_id, one));
    assert(second.ReceiveWsBinary(bytes) && bytes == one);
    second.CloseWs();
    server.Stop();
}

} // namespace

int main() {
    TestPartitionPaletteEncoding();
    TestChunkedVoxelFieldAndOperators();
    TestChunkMergeAndDeliveryFrames();
    TestBinaryWebSocketAndWlbwAoiStreaming();
    TestWebSocketSendOrderAndQueueLimit();

    std::cout << "test_p3_chunked_world_substrate checks=" << g_checks
              << " failures=" << g_failures << "\n";
    return g_failures == 0 ? 0 : 1;
}
