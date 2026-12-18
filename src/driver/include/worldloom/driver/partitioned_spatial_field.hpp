#pragma once

#include <worldloom/core/error_codes.hpp>
#include <worldloom/core/math.hpp>
#include <worldloom/core/types.hpp>
#include <worldloom/driver/hydrology_swe.hpp>
#include <worldloom/driver/minkowski_ccd.hpp>
#include <worldloom/kernel/world_runtime.hpp>
#include <worldloom/protocol/crc32.hpp>

#include <algorithm>
#include <array>
#include <compare>
#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace worldloom::driver {

using namespace worldloom::core;

// ============================================================================
// 1. Spatial Partition Coordinates & Bijective PartitionId Mapping
// ============================================================================

struct SpatialPartitionCoord3D {
    i32 cx = 0;
    i32 cy = 0;
    i32 cz = 0;
    constexpr auto operator<=>(const SpatialPartitionCoord3D&) const noexcept = default;
};

struct SpatialPartitionCoord3DHash {
    usize operator()(const SpatialPartitionCoord3D& c) const noexcept {
        u64 h = static_cast<u64>(static_cast<u32>(c.cx)) * 73856093ULL;
        h ^= static_cast<u64>(static_cast<u32>(c.cy)) * 19349663ULL;
        h ^= static_cast<u64>(static_cast<u32>(c.cz)) * 83492791ULL;
        return static_cast<usize>(h);
    }
};

inline constexpr i32 kMaxSpatialPartitionCoord = 1048575;
inline constexpr i32 kMinSpatialPartitionCoord = -1048576;

[[nodiscard]] inline constexpr kernel::PartitionId SpatialPartitionCoordToId(
    SpatialPartitionCoord3D coord
) noexcept {
    const i32 cx = std::clamp(coord.cx, kMinSpatialPartitionCoord, kMaxSpatialPartitionCoord);
    const i32 cy = std::clamp(coord.cy, kMinSpatialPartitionCoord, kMaxSpatialPartitionCoord);
    const i32 cz = std::clamp(coord.cz, kMinSpatialPartitionCoord, kMaxSpatialPartitionCoord);
    constexpr u64 kMask21 = 0x1FFFFFULL;
    const u64 ux = static_cast<u64>(static_cast<i64>(cx)) & kMask21;
    const u64 uy = static_cast<u64>(static_cast<i64>(cy)) & kMask21;
    const u64 uz = static_cast<u64>(static_cast<i64>(cz)) & kMask21;
    return (1ULL << 63) | (ux << 42) | (uy << 21) | uz;
}

[[nodiscard]] inline constexpr std::optional<SpatialPartitionCoord3D> PartitionIdToSpatialCoord(
    kernel::PartitionId pid
) noexcept {
    if ((pid & (1ULL << 63)) == 0ULL) return std::nullopt;
    constexpr u64 kMask21 = 0x1FFFFFULL;
    auto sign_extend = [](u64 raw) noexcept -> i32 {
        if ((raw & (1ULL << 20)) != 0ULL) {
            return static_cast<i32>(static_cast<i64>(raw | ~kMask21));
        }
        return static_cast<i32>(raw);
    };
    const i32 cx = sign_extend((pid >> 42) & kMask21);
    const i32 cy = sign_extend((pid >> 21) & kMask21);
    const i32 cz = sign_extend(pid & kMask21);
    return SpatialPartitionCoord3D{cx, cy, cz};
}

// ============================================================================
// 2. Multi-Layer Cell Packing & Adaptive Palette Storage
// ============================================================================

// Domain-neutral discrete spatial layers. Concrete worlds map LAYER_0..LAYER_3
// to primary material/terrain, secondary/background, fluid/medium, or signal/light.
enum class SpatialFieldLayer : u8 {
    LAYER_0 = 0,
    LAYER_1 = 1,
    LAYER_2 = 2,
    LAYER_3 = 3
};

inline constexpr usize kSpatialLayerCount = 4;

[[nodiscard]] inline constexpr u32 PackFluidCell(u16 fluid_id, u8 level) noexcept {
    return (static_cast<u32>(fluid_id) << 8) | static_cast<u32>(level);
}

[[nodiscard]] inline constexpr u16 UnpackFluidId(u32 packed) noexcept {
    return static_cast<u16>((packed >> 8) & 0xFFFFu);
}

[[nodiscard]] inline constexpr u8 UnpackFluidLevel(u32 packed) noexcept {
    return static_cast<u8>(packed & 0xFFu);
}

using BlockLight = std::array<u8, 3>;

[[nodiscard]] inline constexpr u16 PackBlockLight(BlockLight rgb) noexcept {
    for (auto& c : rgb) c = c > 15 ? 15 : c;
    if (rgb[0] == rgb[1] && rgb[1] == rgb[2]) return rgb[0];
    return static_cast<u16>(0x8000u | (rgb[2] << 8) | (rgb[1] << 4) | rgb[0]);
}

[[nodiscard]] inline constexpr BlockLight UnpackBlockLight(u32 packed) noexcept {
    const auto level = static_cast<u8>(packed & 15);
    if ((packed & 0x8000u) == 0) return {level, level, level};
    return {level, static_cast<u8>((packed >> 4) & 15), static_cast<u8>((packed >> 8) & 15)};
}

// Earlier package saves used bits 8..10 of the untagged scalar for RGB wires.
[[nodiscard]] inline constexpr u32 NormalizePackageSignalLight(u32 packed) noexcept {
    if ((packed & 0x8000u) != 0) return packed;
    return (packed & ~0x700u) | ((packed & 0x700u) << 16);
}

[[nodiscard]] inline constexpr u32 PackSignalLight(u8 channel_mask, u8 signal_level, u16 packed_scalar) noexcept {
    return (static_cast<u32>(channel_mask) << 24) |
           (static_cast<u32>(signal_level) << 16) |
           static_cast<u32>(packed_scalar);
}

[[nodiscard]] inline constexpr u8 UnpackWireMask(u32 packed) noexcept {
    return static_cast<u8>((packed >> 24) & 0xFFu);
}

[[nodiscard]] inline constexpr u8 UnpackSignalPower(u32 packed) noexcept {
    return static_cast<u8>((packed >> 16) & 0xFFu);
}

[[nodiscard]] inline constexpr u16 UnpackPackedLight(u32 packed) noexcept {
    return static_cast<u16>(packed & 0xFFFFu);
}

enum class PaletteStorageMode : u8 {
    UNIFORM   = 0,
    PALETTE_8 = 1,
    DIRECT_32 = 2
};

class PaletteLayerStorage {
public:
    PaletteLayerStorage() = default;
    explicit PaletteLayerStorage(usize cell_count, u32 fill_value = 0);

    void Init(usize cell_count, u32 fill_value = 0);

    [[nodiscard]] PaletteStorageMode Mode() const noexcept { return mode_; }
    [[nodiscard]] usize CellCount() const noexcept { return cell_count_; }
    [[nodiscard]] usize PaletteSize() const noexcept {
        if (mode_ == PaletteStorageMode::UNIFORM) return 1;
        if (mode_ == PaletteStorageMode::PALETTE_8) return palette_.size();
        return cell_count_;
    }

    [[nodiscard]] bool MayContain(u32 value) const noexcept {
        if (mode_ == PaletteStorageMode::UNIFORM) return uniform_val_ == value;
        return mode_ == PaletteStorageMode::DIRECT_32 || std::find(palette_.begin(), palette_.end(), value) != palette_.end();
    }

    [[nodiscard]] bool IsAllZero() const noexcept {
        return mode_ == PaletteStorageMode::UNIFORM && uniform_val_ == 0u;
    }

    [[nodiscard]] usize IndexByteFootprint() const noexcept {
        return indices8_.size() * sizeof(u8) + direct32_.size() * sizeof(u32);
    }

    [[nodiscard]] u32 Get(usize idx) const noexcept;
    bool Set(usize idx, u32 val);
    void CompactPalette();
    void MaterializeFlat(std::vector<u32>& out) const;
    void LoadFromFlat(std::span<const u32> src);

private:
    usize cell_count_{0};
    PaletteStorageMode mode_{PaletteStorageMode::UNIFORM};
    u32 uniform_val_{0};
    std::vector<u32> palette_;
    std::vector<u8> indices8_;
    std::vector<u32> direct32_;
};

// ============================================================================
// 3. Partition Record, Lifecycle, Dirty Bitmasks & Edit History
// ============================================================================

enum class SpatialPartitionLifecycleState : u8 {
    UNLOADED     = 0,
    LOADED_CLEAN = 1,
    LOADED_DIRTY = 2,
    SLEEPING     = 3
};

struct SpatialCellEdit {
    u64 partition_rev = 0;
    u16 linear_index = 0;
    u8 layer = 0;
    u32 value = 0;
};

struct SpatialPartitionRecord {
    static constexpr usize kMaxEditHistory = 128;

    SpatialPartitionCoord3D coord{};
    SpatialPartitionLifecycleState state{SpatialPartitionLifecycleState::LOADED_CLEAN};
    u64 revision{1};
    u64 synced_runtime_revision{0};
    u64 evicted_through_rev{0};
    u32 pin_count{0};
    u32 observer_pin_count{0};
    u64 last_access_tick{0};
    bool modified_from_procedural{false};
    bool active_simulation{false};
    u64 dirty_subregion_mask{0};
    u8 dirty_border_faces{0}; // bit0:-X, bit1:+X, bit2:-Y, bit3:+Y, bit4:-Z, bit5:+Z
    std::array<PaletteLayerStorage, kSpatialLayerCount> layers{};
    std::vector<SpatialCellEdit> edit_history{};

    [[nodiscard]] u32 TotalPins() const noexcept {
        return pin_count + observer_pin_count;
    }

    void ClearDirtyTracking() noexcept;
    void PushEdit(u16 linear_index, SpatialFieldLayer layer, u32 value);
    [[nodiscard]] bool CollectEditsSince(
        u64 client_acked_rev,
        std::vector<SpatialCellEdit>& out
    ) const;
};

// ============================================================================
// 4. Palette + Varint RLE Wire Codec ("WLP4") & Base64 Blob Codec ("WLSB")
// ============================================================================

class PartitionPaletteRleCodec {
public:
    static constexpr u32 kMagic = 0x574C5034u; // "WLP4"

    [[nodiscard]] static ErrorCode EncodePartition(
        std::span<const u32> cells,
        std::vector<u8>& out_bytes
    );

    [[nodiscard]] static ErrorCode DecodePartition(
        std::span<const u8> encoded,
        usize expected_cells,
        std::vector<u32>& out_cells
    );
};

inline constexpr u32 kSpatialPartitionBlobMagic = 0x574C5342u; // "WLSB"

[[nodiscard]] std::string EncodeSpatialPartitionBlobBase64(const SpatialPartitionRecord& partition);

[[nodiscard]] bool DecodeSpatialPartitionBlobBase64(
    std::string_view b64,
    usize cells_per_partition,
    SpatialPartitionRecord& out
);

// ============================================================================
// 5. Exact Segment Cell Raycasters (Amanatides-Woo DDA)
// ============================================================================

struct SpatialRaycastHit3D {
    bool hit{false};
    i32 cell_x{0}, cell_y{0}, cell_z{0};
    i32 prev_x{0}, prev_y{0}, prev_z{0};
    i32 normal_x{0}, normal_y{0}, normal_z{0};
    f32 distance{0.0f};
    float3 hit_point{0.0f, 0.0f, 0.0f};
};

struct SpatialRaycastHit2D {
    bool hit{false};
    i32 cell_x{0}, cell_y{0};
    i32 prev_x{0}, prev_y{0};
    i32 normal_x{0}, normal_y{0};
    f32 distance{0.0f};
    float2 hit_point{0.0f, 0.0f};
};

// ============================================================================
// 6. PartitionedSpatialField Streaming Lifecycle & Driver Operator Bridges
// ============================================================================

struct SpatialWindowDiff {
    std::vector<SpatialPartitionCoord3D> enter_partitions;
    std::vector<SpatialPartitionCoord3D> leave_partitions;
    std::vector<SpatialPartitionCoord3D> maintain_partitions;
};

using PartitionedSpatialCollisionBridge = SweptAABB3D;
using PartitionedSpatialFluidBridge = ChunkedVoxelFluidSolver;

class PartitionedSpatialField {
public:
    using PartitionGeneratorFn = std::function<void(SpatialPartitionCoord3D, SpatialPartitionRecord&)>;
    using CellSolidFn = std::function<bool(u32 cell_id)>;
    using CellSampler2DFn = std::function<VoxelCellInfo(u32 primary_cell, u32 fluid_packed)>;

    static constexpr i32 kMaxPartitionAxis = 256;
    static constexpr usize kMaxCellsPerPartition = 65535u;

    explicit PartitionedSpatialField(i32 partition_sx = 16, i32 partition_sy = 16, i32 partition_sz = 16) noexcept;

    void ConfigureDimensions(i32 partition_sx, i32 partition_sy, i32 partition_sz) noexcept;

    [[nodiscard]] ErrorCode TryConfigureDimensions(
        i32 partition_sx,
        i32 partition_sy,
        i32 partition_sz,
        std::string* error_message = nullptr
    );

    [[nodiscard]] i32 PartitionSizeX() const noexcept { return partition_sx_; }
    [[nodiscard]] i32 PartitionSizeY() const noexcept { return partition_sy_; }
    [[nodiscard]] i32 PartitionSizeZ() const noexcept { return partition_sz_; }
    [[nodiscard]] bool Is3D() const noexcept { return is_3d_; }
    [[nodiscard]] usize CellsPerPartition() const noexcept {
        return static_cast<usize>(partition_sx_) * partition_sy_ * partition_sz_;
    }

    [[nodiscard]] usize LoadedPartitionCount() const noexcept { return partitions_.size(); }
    [[nodiscard]] usize DirtyPartitionCount() const noexcept;

    void Clear();
    void AdvanceTickCounter(u64 delta = 1) noexcept;
    [[nodiscard]] u64 CurrentTick() const noexcept { return current_tick_; }

    void SetGenerator(PartitionGeneratorFn fn);

    [[nodiscard]] SpatialPartitionCoord3D WorldToPartition(i32 wx, i32 wy, i32 wz = 0) const noexcept;
    [[nodiscard]] std::tuple<SpatialPartitionCoord3D, u16, u16, u16, u16> Locate(
        i32 wx, i32 wy, i32 wz = 0
    ) const noexcept;

    [[nodiscard]] u16 LinearIndex(u16 lx, u16 ly, u16 lz = 0) const noexcept {
        return static_cast<u16>((static_cast<usize>(lz) * partition_sy_ + ly) * partition_sx_ + lx);
    }

    [[nodiscard]] const SpatialPartitionRecord* FindPartition(SpatialPartitionCoord3D coord) const noexcept;
    [[nodiscard]] SpatialPartitionRecord* FindPartitionMutable(SpatialPartitionCoord3D coord) noexcept;

    SpatialPartitionRecord& EnsurePartition(SpatialPartitionCoord3D coord);
    void InstallLoadedPartition(SpatialPartitionRecord rec);

    [[nodiscard]] u32 PeekCell(i32 wx, i32 wy, i32 wz, SpatialFieldLayer layer = SpatialFieldLayer::LAYER_0) const noexcept;
    [[nodiscard]] u32 GetCell(i32 wx, i32 wy, i32 wz, SpatialFieldLayer layer = SpatialFieldLayer::LAYER_0);
    bool SetCell(
        i32 wx,
        i32 wy,
        i32 wz,
        SpatialFieldLayer layer,
        u32 value,
        bool mark_modified = true
    );

    [[nodiscard]] bool AcquirePin(SpatialPartitionCoord3D coord);
    bool ReleasePin(SpatialPartitionCoord3D coord) noexcept;

    SpatialWindowDiff UpdateObserverWindow(
        u64 observer_id,
        SpatialPartitionCoord3D center,
        i32 rxz,
        i32 ry = 0
    );
    void RemoveObserver(u64 observer_id) noexcept;

    usize EvictUnpinnedCleanPartitions(usize max_keep = 0);
    usize EvictUnpinnedPersistedPartitions();

    template <typename Callback>
    void ForEachModifiedPartition(Callback&& cb) {
        for (auto& [_, rec] : partitions_) {
            if (rec.modified_from_procedural) cb(rec);
        }
    }

    template <typename Callback>
    void ForEachLoadedPartition(Callback&& cb) const {
        for (const auto& [_, rec] : partitions_) cb(rec);
    }

    void SyncFromFluidSolver(
        const ChunkedVoxelFluidSolver& solver,
        std::span<const VoxelFluidKey> keys
    );
    void ExportToFluidSolver(ChunkedVoxelFluidSolver& solver) const;

    [[nodiscard]] VoxelSampler3D MakeSampler3D(CellSolidFn is_solid_cell = nullptr) const;
    [[nodiscard]] VoxelSampler2D MakeSampler2D(CellSampler2DFn mapper = nullptr) const;

    [[nodiscard]] static SpatialRaycastHit3D CastSegment3D(
        float3 start,
        float3 end,
        const std::function<bool(i32 x, i32 y, i32 z)>& is_solid
    );

    [[nodiscard]] static SpatialRaycastHit2D CastSegment2D(
        float2 start,
        float2 end,
        const std::function<bool(i32 x, i32 y)>& is_solid
    );

private:
    [[nodiscard]] static i32 DivFloor(i32 a, i32 b) noexcept;
    void WakePartitionIfLoaded(SpatialPartitionCoord3D coord) noexcept;

    i32 partition_sx_{16};
    i32 partition_sy_{16};
    i32 partition_sz_{16};
    bool is_3d_{true};
    u64 current_tick_{0};
    PartitionGeneratorFn generator_;
    std::unordered_map<SpatialPartitionCoord3D, SpatialPartitionRecord, SpatialPartitionCoord3DHash> partitions_;
    std::unordered_map<u64, std::unordered_set<SpatialPartitionCoord3D, SpatialPartitionCoord3DHash>> observer_windows_;
};

} // namespace worldloom::driver
