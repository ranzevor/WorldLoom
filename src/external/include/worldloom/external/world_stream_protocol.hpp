#pragma once

#include <worldloom/core/error_codes.hpp>
#include <worldloom/core/math.hpp>
#include <worldloom/core/types.hpp>
#include <worldloom/external/deltablock_broadcast.hpp>
#include <worldloom/external/quadtree_aoi.hpp>
#include <worldloom/kernel/csr_graph.hpp>
#include <worldloom/kernel/world_relations.hpp>
#include <worldloom/kernel/world_runtime.hpp>
#include <worldloom/kernel/world_values.hpp>
#include <worldloom/protocol/crc32.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace worldloom::external {

using namespace worldloom::core;
using namespace worldloom::protocol;

// ============================================================================
// 1. "WLST" Binary WebSocket Stream Transport Format (RFC 6455 opcode = 0x2)
// ============================================================================

inline constexpr u32 kWorldStreamMagic = 0x574C5354u; // "WLST"
inline constexpr u8  kWorldStreamVersion = 1u;

enum class WorldStreamFrameType : u8 {
    SERVER_HELLO             = 0x01u,
    PARTITION_FULL_BATCH     = 0x02u,
    PARTITION_CELL_PATCH     = 0x03u,
    PARTITION_UNLOAD_BATCH   = 0x04u,
    ENTITY_DELTA_BATCH       = 0x05u,
    WORLD_EVENT_BATCH        = 0x06u,
    SERVER_POSE_SNAPSHOT     = 0x07u,

    CLIENT_HELLO_SUBSCRIBE   = 0x81u,
    CLIENT_INPUT_CMD         = 0x82u,
    CLIENT_SPATIAL_ACTION    = 0x83u,
    CLIENT_CONTAINER_ACTION  = 0x84u,
    CLIENT_DELIVERY_ACK      = 0x85u
};

enum class WorldStreamViewMode : u8 {
    PARTICIPANT_EPISTEMIC = 0u,
    AUTHOR_FULL           = 1u
};

struct WorldStreamServerHello {
    bool is_3d{true};
    u16 partition_sx{16};
    u16 partition_sy{16};
    u16 partition_sz{16};
    u16 tick_hz{20};
    u64 participant_entity_id{0};
    u64 world_revision{0};
    i64 world_time{0};
    u8 view_mode{static_cast<u8>(WorldStreamViewMode::PARTICIPANT_EPISTEMIC)};
    std::string world_id{};
    std::string branch_id{};
};

struct WorldStreamPartitionFull {
    i32 cx{0};
    i32 cy{0};
    i32 cz{0};
    u64 partition_revision{1};
    u8 layer_mask{0};
    std::array<std::vector<u8>, 4> encoded_layers{}; // each non-zero layer is "WLC4" palette+RLE payload
};

struct WorldStreamCellEdit {
    u16 linear_index{0};
    u8  layer{0};
    u32 value{0};
};

struct WorldStreamPartitionPatch {
    i32 cx{0};
    i32 cy{0};
    i32 cz{0};
    u64 partition_revision{1};
    std::vector<WorldStreamCellEdit> edits{};
};

using WorldStreamPartitionUnload = AoiChunkKey;

struct WorldStreamRelationSummary {
    u64 relation_id{0};
    u64 type_id{0};
    u64 src_entity{0};
    u64 dst_entity{0};
    i64 slot_or_channel{0};
    f64 weight{0.0};
    [[nodiscard]] bool operator==(const WorldStreamRelationSummary&) const = default;
};

struct WorldStreamEntityDelta {
    u64 world_revision{0};
    i64 world_time{0};
    u32 acked_input_seq{0};
    std::vector<u64> enter_entities{};
    std::vector<u64> leave_entities{};
    std::vector<kernel::StateMutation> mutations{};
    std::vector<WorldStreamRelationSummary> active_relations{};
};

struct WorldStreamEvent {
    u16 event_kind{0};
    f32 x{0.0f};
    f32 y{0.0f};
    f32 z{0.0f};
    u64 source_entity{0};
    u32 param_a{0};
    i32 param_b{0};
};

struct WorldStreamClientHello {
    std::string participant_name{};
    u16 view_radius_xz{2};
    u16 view_radius_y{2};
    u32 capability_flags{0};
    std::string requested_world_id{};
    std::string requested_branch_id{};
};

struct WorldStreamClientInput {
    u32 input_seq{0};
    u32 client_tick{0};
    f32 move_x{0.0f};
    f32 move_y{0.0f};
    f32 move_z{0.0f};
    f32 yaw{0.0f};
    f32 pitch{0.0f};
    u32 buttons_mask{0};
    u16 selected_slot{0};
};

struct WorldStreamSpatialAction {
    u8 action_kind{0}; // e.g. 1=remove/extract, 2=place/set, 3=interact
    i32 cell_x{0};
    i32 cell_y{0};
    i32 cell_z{0};
    i8 face{0};
    u8 layer{0};
    u32 material_or_item_id{0};
};

struct WorldStreamContainerAction {
    u8 action_kind{0}; // e.g. 1=transfer, 2=equip, 3=unequip, 4=drop, 5=transform
    u64 container_entity_id{0};
    i32 src_slot{0};
    i32 dst_slot{0};
    u32 count_or_recipe_id{0};
};

// High-frequency kinematic pose entry (opcode 0x07 SERVER_POSE_SNAPSHOT; zero WAL/OCC commit)
struct WorldStreamPoseEntry {
    u64 entity_id{0};
    u32 acked_input_seq{0};
    f32 x{0.0f};
    f32 y{0.0f};
    f32 z{0.0f};
    f32 vx{0.0f};
    f32 vy{0.0f};
    f32 vz{0.0f};
    f32 yaw{0.0f};
    f32 pitch{0.0f};
    u32 state_flags{0}; // bit0=on_ground, bit1=in_fluid, bit2=on_climbable, bit3=gliding, bit4=grapple
    [[nodiscard]] bool operator==(const WorldStreamPoseEntry&) const = default;
};

struct WorldStreamPoseSnapshot {
    u64 server_tick{0};
    u64 world_revision{0};
    std::vector<WorldStreamPoseEntry> poses{};
    [[nodiscard]] bool operator==(const WorldStreamPoseSnapshot&) const = default;
};

// Independent 3-stage durable delivery ACK (opcode 0x85 CLIENT_DELIVERY_ACK)
struct WorldStreamDeliveryAck {
    u8 ack_stage{0}; // 0=TRANSPORT, 1=APPLIED, 2=PLAYBACK
    u8 media_channel{0};
    u64 ack_position{0};
    u64 network_seq{0};
    u64 state_revision{0};
    std::string subscription_id{};
    std::string delivery_id{};
    [[nodiscard]] bool operator==(const WorldStreamDeliveryAck&) const = default;
};

// ============================================================================
// 2. WorldStreamCodec (Encode / Decode for all Server <-> Client Frames)
// ============================================================================

class WorldStreamCodec {
public:
    [[nodiscard]] static ErrorCode PeekFrameType(std::span<const u8> frame, WorldStreamFrameType& out_type) noexcept;

    [[nodiscard]] static ErrorCode EncodeServerHello(const WorldStreamServerHello& msg, std::vector<u8>& out);
    [[nodiscard]] static ErrorCode DecodeServerHello(std::span<const u8> frame, WorldStreamServerHello& out);

    [[nodiscard]] static ErrorCode EncodePartitionFullBatch(std::span<const WorldStreamPartitionFull> partitions, std::vector<u8>& out);
    [[nodiscard]] static ErrorCode DecodePartitionFullBatch(std::span<const u8> frame, std::vector<WorldStreamPartitionFull>& out);

    [[nodiscard]] static ErrorCode EncodePartitionCellPatchBatch(std::span<const WorldStreamPartitionPatch> batches, std::vector<u8>& out);
    [[nodiscard]] static ErrorCode DecodePartitionCellPatchBatch(std::span<const u8> frame, std::vector<WorldStreamPartitionPatch>& out);

    [[nodiscard]] static ErrorCode EncodePartitionUnloadBatch(std::span<const WorldStreamPartitionUnload> keys, std::vector<u8>& out);
    [[nodiscard]] static ErrorCode DecodePartitionUnloadBatch(std::span<const u8> frame, std::vector<WorldStreamPartitionUnload>& out);

    [[nodiscard]] static ErrorCode EncodeEntityDeltaBatch(const WorldStreamEntityDelta& msg, std::vector<u8>& out);
    [[nodiscard]] static ErrorCode DecodeEntityDeltaBatch(std::span<const u8> frame, WorldStreamEntityDelta& out);

    [[nodiscard]] static ErrorCode EncodeWorldEventBatch(std::span<const WorldStreamEvent> events, std::vector<u8>& out);
    [[nodiscard]] static ErrorCode DecodeWorldEventBatch(std::span<const u8> frame, std::vector<WorldStreamEvent>& out);

    [[nodiscard]] static ErrorCode EncodeClientHelloSubscribe(const WorldStreamClientHello& msg, std::vector<u8>& out);
    [[nodiscard]] static ErrorCode DecodeClientHelloSubscribe(std::span<const u8> frame, WorldStreamClientHello& out);

    [[nodiscard]] static ErrorCode EncodeClientInputCmd(const WorldStreamClientInput& msg, std::vector<u8>& out);
    [[nodiscard]] static ErrorCode DecodeClientInputCmd(std::span<const u8> frame, WorldStreamClientInput& out) noexcept;

    [[nodiscard]] static ErrorCode EncodeClientSpatialAction(const WorldStreamSpatialAction& msg, std::vector<u8>& out);
    [[nodiscard]] static ErrorCode DecodeClientSpatialAction(std::span<const u8> frame, WorldStreamSpatialAction& out) noexcept;

    [[nodiscard]] static ErrorCode EncodeClientContainerAction(const WorldStreamContainerAction& msg, std::vector<u8>& out);
    [[nodiscard]] static ErrorCode DecodeClientContainerAction(std::span<const u8> frame, WorldStreamContainerAction& out) noexcept;

    [[nodiscard]] static ErrorCode EncodeServerPoseSnapshot(const WorldStreamPoseSnapshot& msg, std::vector<u8>& out);
    [[nodiscard]] static ErrorCode DecodeServerPoseSnapshot(std::span<const u8> frame, WorldStreamPoseSnapshot& out);

    [[nodiscard]] static ErrorCode EncodeClientDeliveryAck(const WorldStreamDeliveryAck& msg, std::vector<u8>& out);
    [[nodiscard]] static ErrorCode DecodeClientDeliveryAck(std::span<const u8> frame, WorldStreamDeliveryAck& out);
};

// ============================================================================
// 3. WorldAoiStreamEngine: AOI Partitions + 1-Hop CSR Entities & Field Deltas
// ============================================================================

struct WorldAoiSchemaConfig {
    u32 field_entity_kind{},field_alive{};
    u32 field_pos_x{},field_pos_y{},field_pos_z{};
    u32 kind_partition_override{};
    u64 rel_type_contains{},rel_type_equipped{};
    u32 attr_slot_index{};
    u32 field_cell_x{},field_cell_y{},field_cell_z{};
    std::string partition_class,authority_class,anchor_class;
};

class WorldStreamViewFilter {
public:
    virtual ~WorldStreamViewFilter() = default;
    [[nodiscard]] virtual bool EntityVisible(u64 entity) const noexcept = 0;
    [[nodiscard]] virtual bool FieldVisible(u64 entity, u32 field) const noexcept = 0;
    [[nodiscard]] virtual bool RelationVisible(u64 relation) const noexcept = 0;
    // Within a subscription a nonzero version denotes the exact visible field
    // set and values of this entity. Views without such a version diff every field.
    [[nodiscard]] virtual u64 VisibleFieldsVersion(u64) const noexcept { return 0; }
};

class WorldAoiStreamEngine {
public:
    struct ClientStreamState {
        u64 conn_id{0};
        u64 participant_entity{0};
        u64 open_container_entity{0};
        f32 obs_x{0.0f};
        f32 obs_y{0.0f};
        f32 obs_z{0.0f};
        i32 rxz{2};
        i32 ry{2};
        u32 acked_input_seq{0};
        u32 last_sent_acked_seq{0};
        bool sent_initial_entity_frame{false};
        bool has_partition_center{false};
        WorldStreamPartitionUnload last_partition_center{};
        const void* partition_source{};
        u64 complete_partition_version{}, partition_reset_version{};
        std::unordered_map<WorldStreamPartitionUnload, u64, AoiChunkKeyHash> loaded_partitions{};
        std::unordered_map<u64, std::map<u32, kernel::PropertyValue>> known_entities{};
        std::vector<WorldStreamRelationSummary> known_relations{};
        std::unordered_map<u64, u64> known_field_versions{};
    };

    void RegisterClient(
        u64 conn_id,
        u64 participant_entity,
        f32 pos_x,
        f32 pos_y,
        f32 pos_z,
        i32 rxz = 2,
        i32 ry = 2,
        u64 open_container_entity = 0
    );

    [[nodiscard]] bool IsEntityVisible(u64 conn_id, u64 entity) const noexcept {
        const auto client = clients_.find(conn_id);
        return client != clients_.end() && (entity == client->second.participant_entity || client->second.known_entities.contains(entity));
    }

    void UpdateClientObserver(
        u64 conn_id,
        f32 pos_x,
        f32 pos_y,
        f32 pos_z,
        std::optional<i32> rxz = std::nullopt,
        std::optional<i32> ry = std::nullopt,
        std::optional<u64> open_container_entity = std::nullopt
    );

    void SetClientAckedInputSeq(u64 conn_id, u32 seq);
    void RemoveClient(u64 conn_id);
    [[nodiscard]] bool HasClients() const noexcept { return !clients_.empty(); }
    [[nodiscard]] const ClientStreamState* FindClient(u64 conn_id) const noexcept;

    template <typename TPartitionAdapter>
    [[nodiscard]] std::vector<std::vector<u8>> BuildTickFramesForClient(
        u64 conn_id,
        const kernel::WorldSnapshot& snap,
        const kernel::RelationCsrGraph& csr_graph,
        TPartitionAdapter& partition_adapter,
        const WorldAoiSchemaConfig& cfg = {}
    ) {
        std::vector<std::vector<u8>> frames;
        auto cit = clients_.find(conn_id);
        if (cit == clients_.end()) return frames;
        auto& cli = cit->second;

        cli.complete_partition_version = 0;
        cli.partition_source = nullptr;
        const bool is_3d = partition_adapter.Is3D();
        const i32 effective_rz = is_3d ? cli.rxz : 0;
        const i32 effective_ry = cli.ry;
        const auto c3 = partition_adapter.PartitionCoordForPos3(cli.obs_x, cli.obs_y, cli.obs_z);
        const WorldStreamPartitionUnload center{c3[0], c3[1], c3[2]};

        std::vector<WorldStreamPartitionUnload> unload_keys;
        std::vector<WorldStreamPartitionFull> full_partitions;
        std::vector<WorldStreamPartitionPatch> patch_batches;

        std::unordered_set<WorldStreamPartitionUnload, AoiChunkKeyHash> desired;
        for (i32 dy = -effective_ry; dy <= effective_ry; ++dy) {
            for (i32 dz = -effective_rz; dz <= effective_rz; ++dz) {
                for (i32 dx = -cli.rxz; dx <= cli.rxz; ++dx) {
                    desired.insert(WorldStreamPartitionUnload{center.cx + dx, center.cy + dy, center.cz + dz});
                }
            }
        }

        if (cli.has_partition_center) {
            for (auto it = cli.loaded_partitions.begin(); it != cli.loaded_partitions.end(); ) {
                if (!desired.contains(it->first)) {
                    unload_keys.push_back(it->first);
                    it = cli.loaded_partitions.erase(it);
                } else {
                    ++it;
                }
            }
        }
        cli.has_partition_center = true;
        cli.last_partition_center = center;

        auto append_full_partition = [&](const WorldStreamPartitionUnload& k) {
            u64 rev = 1;
            std::array<std::vector<u32>, 4> flat;
            u8 lmask = 0;
            if (!partition_adapter.ExtractPartitionFlatLayers(k.cx, k.cy, k.cz, rev, flat, lmask)) return;
            WorldStreamPartitionFull full;
            full.cx = k.cx;
            full.cy = k.cy;
            full.cz = k.cz;
            full.partition_revision = rev;
            full.layer_mask = lmask;
            for (usize l = 0; l < 4u; ++l) {
                if ((lmask & static_cast<u8>(1u << l)) != 0u) {
                    (void)ChunkPaletteRleCodec::EncodeChunk(flat[l], full.encoded_layers[l]);
                }
            }
            full_partitions.push_back(std::move(full));
            cli.loaded_partitions[k] = rev;
        };

        for (const auto& k : desired) {
            const auto loaded_it = cli.loaded_partitions.find(k);
            if (loaded_it == cli.loaded_partitions.end()) {
                append_full_partition(k);
                continue;
            }
            const u64 cur_rev = partition_adapter.PartitionRevision3(k.cx, k.cy, k.cz);
            if (cur_rev > loaded_it->second) {
                u64 out_rev = cur_rev;
                std::vector<WorldStreamCellEdit> edits;
                const bool ok_inc = partition_adapter.VisitPartitionEditsSince(
                    k.cx, k.cy, k.cz, loaded_it->second, out_rev,
                    [&](u16 linear_idx, u8 layer, u32 val) {
                        edits.push_back(WorldStreamCellEdit{linear_idx, layer, val});
                    });
                if (ok_inc) {
                    if (!edits.empty()) {
                        patch_batches.push_back(WorldStreamPartitionPatch{
                            k.cx, k.cy, k.cz, out_rev, std::move(edits)});
                    }
                    loaded_it->second = out_rev;
                } else {
                    append_full_partition(k);
                }
            }
        }

        if (!unload_keys.empty()) {
            std::vector<u8> bytes;
            if (WorldStreamCodec::EncodePartitionUnloadBatch(unload_keys, bytes) == ErrorCode::SUCCESS) {
                frames.push_back(std::move(bytes));
            }
        }
        if (!full_partitions.empty()) {
            std::vector<u8> bytes;
            if (WorldStreamCodec::EncodePartitionFullBatch(full_partitions, bytes) == ErrorCode::SUCCESS) {
                frames.push_back(std::move(bytes));
            }
        }
        if (!patch_batches.empty()) {
            std::vector<u8> bytes;
            if (WorldStreamCodec::EncodePartitionCellPatchBatch(patch_batches, bytes) == ErrorCode::SUCCESS) {
                frames.push_back(std::move(bytes));
            }
        }

        std::unordered_set<u64> entity_aoi;
        auto filter_entity_coord = [&](const kernel::EntityState& ent) -> std::optional<WorldStreamPartitionUnload> {
            if (const auto kt = ent.fields.find(cfg.field_entity_kind); kt != ent.fields.end()) {
                if (const auto* sv = std::get_if<i64>(&kt->second.StorageValue());
                    sv && *sv == static_cast<i64>(cfg.kind_partition_override)) {
                    return std::nullopt;
                }
            }
            if (const auto at = ent.fields.find(cfg.field_alive); at != ent.fields.end()) {
                if (const auto* bv = std::get_if<bool>(&at->second.StorageValue()); bv && !(*bv)) {
                    return std::nullopt;
                }
            }
            auto read_real = [&](u32 fid) -> std::optional<f32> {
                const auto it = ent.fields.find(fid);
                if (it == ent.fields.end()) return std::nullopt;
                if (const auto* rv = std::get_if<f64>(&it->second.StorageValue())) {
                    return std::isfinite(*rv) ? std::optional<f32>(static_cast<f32>(*rv)) : std::nullopt;
                }
                return std::nullopt;
            };
            const auto px = read_real(cfg.field_pos_x);
            const auto py = read_real(cfg.field_pos_y);
            if (!px || !py) return std::nullopt;
            const f32 pz = is_3d ? read_real(cfg.field_pos_z).value_or(0.0f) : 0.0f;
            const auto ec3 = partition_adapter.PartitionCoordForPos3(*px, *py, pz);
            return WorldStreamPartitionUnload{ec3[0], ec3[1], ec3[2]};
        };

        for (const auto& [id, ent] : snap.entities) {
            if (const auto ec = filter_entity_coord(ent)) {
                if (cli.loaded_partitions.contains(*ec)) {
                    entity_aoi.insert(id.value);
                }
            }
        }

        FinalizeEntityAndRelationFrames(cli, snap, csr_graph, cfg, std::move(entity_aoi), frames);
        return frames;
    }

    template <typename TProjectionAdapter>
    [[nodiscard]] std::vector<std::vector<u8>> BuildTickFramesForProjection(
        u64 conn_id,
        const kernel::WorldSnapshot& snap,
        const kernel::RelationCsrGraph& csr_graph,
        const TProjectionAdapter& projection,
        const WorldAoiSchemaConfig& cfg = {},
        std::chrono::steady_clock::duration* generation_budget = nullptr,
        const WorldStreamViewFilter* view = nullptr,
        std::pair<u64, u64> partition_versions = {}
    ) {
        std::vector<std::vector<u8>> frames;
        auto cit = clients_.find(conn_id);
        if (cit == clients_.end()) return frames;
        auto& cli = cit->second;

        std::unordered_set<u64> entity_aoi;
        entity_aoi.reserve(cli.known_entities.size());
        if (!projection.IsSpatial()) {
            cli.complete_partition_version = 0;
            cli.partition_source = nullptr;
            for (const auto& [id, ent] : snap.entities) {
                if (view && !view->EntityVisible(id.value)) continue;
                if (const auto kt = ent.fields.find(cfg.field_entity_kind); kt != ent.fields.end()) {
                    if (const auto* ts = std::get_if<std::string>(&kt->second.StorageValue()); ts && !cfg.partition_class.empty() && *ts==cfg.partition_class) {
                        continue;
                    }
                }
                entity_aoi.insert(id.value);
            }
            FinalizeEntityAndRelationFrames(cli, snap, csr_graph, cfg, std::move(entity_aoi), frames, view);
            return frames;
        }

        const bool is_3d = (projection.Dimensions() == 3);
        const i32 effective_rz = is_3d ? cli.rxz : 0;
        const i32 effective_ry = cli.ry;
        const auto c3 = projection.PartitionCoordForPos(cli.obs_x, cli.obs_y, cli.obs_z);
        const WorldStreamPartitionUnload center{c3[0], c3[1], c3[2]};

        const auto [version, reset_version] = partition_versions;
        const bool same_source = cli.partition_source == &projection && cli.partition_reset_version == reset_version;
        const bool reuse = version && same_source && cli.has_partition_center &&
            cli.last_partition_center == center && cli.complete_partition_version == version;
        if (!reuse) {
            if (!same_source) {
                for (auto& [key, revision] : cli.loaded_partitions) { (void)key; revision = 0; }
            }
            cli.partition_source = &projection;
            cli.partition_reset_version = reset_version;
            bool complete = true;
            std::vector<WorldStreamPartitionUnload> unload_keys;
            std::vector<WorldStreamPartitionFull> full_partitions;
            for (const auto& [key, revision] : cli.loaded_partitions) {
                (void)revision;
                if (std::abs(key.cx - center.cx) > cli.rxz || std::abs(key.cy - center.cy) > effective_ry ||
                    std::abs(key.cz - center.cz) > effective_rz) unload_keys.push_back(key);
            }
            cli.has_partition_center = true;
            cli.last_partition_center = center;

            auto stream_partition = [&](const WorldStreamPartitionUnload& k) {
                if (!complete && generation_budget && full_partitions.size() >= 24) return;
                const auto loaded_it = cli.loaded_partitions.find(k);
                bool generate = false;
                if constexpr (requires { projection.PartitionRevisionIfLoaded(k.cx, k.cy, k.cz); }) {
                    const u64 fast_rev = projection.PartitionRevisionIfLoaded(k.cx, k.cy, k.cz);
                    if (loaded_it != cli.loaded_partitions.end() && fast_rev != 0 && fast_rev == loaded_it->second) return;
                    generate = !fast_rev;
                    if (generate && generation_budget && *generation_budget <= std::chrono::steady_clock::duration::zero()) {
                        complete = false;
                        return;
                    }
                }
                if (generation_budget && full_partitions.size() >= 24) { complete = false; return; }
                u64 rev = 0;
                u8 lmask = 0;
                std::array<std::vector<u8>, 4> layers;
                const auto start = generate && generation_budget ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
                const bool exported = projection.ExportPartitionWlc4(k.cx, k.cy, k.cz, rev, lmask, layers);
                if (generate && generation_budget) *generation_budget -= std::chrono::steady_clock::now() - start;
                if (!exported) { complete = false; return; }
                if (loaded_it == cli.loaded_partitions.end() || rev != loaded_it->second) {
                    WorldStreamPartitionFull full;
                    full.cx = k.cx;
                    full.cy = k.cy;
                    full.cz = k.cz;
                    full.partition_revision = rev;
                    full.layer_mask = lmask;
                    full.encoded_layers = std::move(layers);
                    full_partitions.push_back(std::move(full));
                }
            };
            for (int radius = 0; radius <= cli.rxz; ++radius) {
                const int depth = is_3d ? radius : 0;
                for (int dz = -depth; dz <= depth; ++dz) {
                    const int stride = (is_3d && std::abs(dz) == radius) ? 1 : (std::max)(1, 2 * radius);
                    for (int dx = -radius; dx <= radius; dx += stride)
                        for (int dy = -effective_ry; dy <= effective_ry; ++dy)
                            stream_partition({center.cx + dx, center.cy + dy, center.cz + dz});
                }
            }

            if (!unload_keys.empty()) {
                std::vector<u8> bytes;
                if (WorldStreamCodec::EncodePartitionUnloadBatch(unload_keys, bytes) == ErrorCode::SUCCESS) {
                    for (const auto& key : unload_keys) cli.loaded_partitions.erase(key);
                    frames.push_back(std::move(bytes));
                } else complete = false;
            }
            if (!full_partitions.empty()) {
                std::vector<u8> bytes;
                if (WorldStreamCodec::EncodePartitionFullBatch(full_partitions, bytes) == ErrorCode::SUCCESS) {
                    for (const auto& p : full_partitions) cli.loaded_partitions[{p.cx, p.cy, p.cz}] = p.partition_revision;
                    frames.push_back(std::move(bytes));
                } else complete = false;
            }
            cli.complete_partition_version = complete ? version : 0;
        }

        for (const auto& [id, ent] : snap.entities) {
            if (view && !view->EntityVisible(id.value)) continue;
            bool is_authority = false;
            if (const auto kt = ent.fields.find(cfg.field_entity_kind); kt != ent.fields.end()) {
                if (const auto* sv = std::get_if<i64>(&kt->second.StorageValue());
                    sv && *sv == static_cast<i64>(cfg.kind_partition_override)) {
                    continue;
                }
                if (const auto* ts = std::get_if<std::string>(&kt->second.StorageValue())) {
                    if (!cfg.partition_class.empty() && *ts==cfg.partition_class) continue;
                    if (!cfg.authority_class.empty() && *ts==cfg.authority_class) is_authority = true;
                }
            }
            if (const auto at = ent.fields.find(cfg.field_alive); at != ent.fields.end()) {
                if (const auto* bv = std::get_if<bool>(&at->second.StorageValue()); bv && !(*bv)) {
                    continue;
                }
            }
            if (is_authority) {
                entity_aoi.insert(id.value);
                continue;
            }
            auto read_num = [&](u32 fid) -> std::optional<f32> {
                if (view && !view->FieldVisible(id.value, fid)) return std::nullopt;
                const auto it = ent.fields.find(fid);
                if (it == ent.fields.end()) return std::nullopt;
                if (const auto* rv = std::get_if<f64>(&it->second.StorageValue())) {
                    return std::isfinite(*rv) ? std::optional<f32>(static_cast<f32>(*rv)) : std::nullopt;
                }
                if (const auto* iv = std::get_if<i64>(&it->second.StorageValue())) {
                    return static_cast<f32>(*iv);
                }
                return std::nullopt;
            };
            const auto kind = ent.fields.find(cfg.field_entity_kind);
            const auto* tag = kind != ent.fields.end() ? std::get_if<std::string>(&kind->second.StorageValue()) : nullptr;
            const bool anchored = tag && !cfg.anchor_class.empty() && *tag==cfg.anchor_class;
            auto px = read_num(anchored ? cfg.field_cell_x : cfg.field_pos_x);
            auto py = read_num(anchored ? cfg.field_cell_y : cfg.field_pos_y);
            std::optional<f32> pz = is_3d ? read_num(anchored ? cfg.field_cell_z : cfg.field_pos_z) : std::optional<f32>(0.0f);
            if (!px || !py) {
                px = read_num(cfg.field_cell_x);
                py = read_num(cfg.field_cell_y);
                pz = is_3d ? read_num(cfg.field_cell_z) : std::optional<f32>(0.0f);
            }
            if (!px || !py) continue;
            const auto ec3 = projection.PartitionCoordForPos(*px, *py, pz.value_or(0.0f));
            if (cli.loaded_partitions.contains(WorldStreamPartitionUnload{ec3[0], ec3[1], ec3[2]})) {
                entity_aoi.insert(id.value);
            }
        }

        FinalizeEntityAndRelationFrames(cli, snap, csr_graph, cfg, std::move(entity_aoi), frames, view);
        return frames;
    }

private:
    void FinalizeEntityAndRelationFrames(
        ClientStreamState& cli,
        const kernel::WorldSnapshot& snap,
        const kernel::RelationCsrGraph& csr_graph,
        const WorldAoiSchemaConfig& cfg,
        std::unordered_set<u64> visible_set,
        std::vector<std::vector<u8>>& out_frames,
        const WorldStreamViewFilter* view = nullptr
    );

    std::unordered_map<u64, ClientStreamState> clients_;
};

} // namespace worldloom::external
