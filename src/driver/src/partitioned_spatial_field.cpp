#include <worldloom/driver/partitioned_spatial_field.hpp>

#include <array>
#include <cmath>
#include <limits>
#include <map>

namespace worldloom::driver {

namespace spatial_blob_detail {

static void AppendU32LE(std::vector<u8>& out, u32 v) {
    for (int i = 0; i < 4; ++i) out.push_back(static_cast<u8>((v >> (i * 8)) & 0xFFu));
}

static void AppendU64LE(std::vector<u8>& out, u64 v) {
    for (int i = 0; i < 8; ++i) out.push_back(static_cast<u8>((v >> (i * 8)) & 0xFFu));
}

static void AppendVarint32(u32 v, std::vector<u8>& out) {
    while (v >= 0x80u) {
        out.push_back(static_cast<u8>((v & 0x7Fu) | 0x80u));
        v >>= 7;
    }
    out.push_back(static_cast<u8>(v & 0x7Fu));
}

// Both WLP4 packets and persisted layers assign palette IDs in first-cell order.
static void AppendPaletteRuns(std::span<const u32> cells, std::vector<u8>& out) {
    std::vector<u32> palette;
    std::unordered_map<u32, u32> ids;
    std::vector<u8> runs;
    for (usize i = 0; i < cells.size();) {
        const usize begin = i;
        const u32 value = cells[i++];
        while (i < cells.size() && cells[i] == value) ++i;
        const auto [it, inserted] = ids.try_emplace(value, static_cast<u32>(palette.size()));
        if (inserted) palette.push_back(value);
        AppendVarint32(it->second, runs);
        AppendVarint32(static_cast<u32>(i - begin), runs);
    }
    AppendVarint32(static_cast<u32>(cells.size()), out);
    AppendVarint32(static_cast<u32>(palette.size()), out);
    for (const u32 value : palette) AppendVarint32(value, out);
    out.reserve(out.size() + runs.size() + sizeof(u32));
    out.insert(out.end(), runs.begin(), runs.end());
}

static bool ReadU32LE(std::span<const u8> src, usize& pos, u32& out) noexcept {
    if (pos + 4 > src.size()) return false;
    u32 v = 0;
    for (int i = 0; i < 4; ++i) v |= static_cast<u32>(src[pos + i]) << (i * 8);
    out = v;
    pos += 4;
    return true;
}

static bool ReadU64LE(std::span<const u8> src, usize& pos, u64& out) noexcept {
    if (pos + 8 > src.size()) return false;
    u64 v = 0;
    for (int i = 0; i < 8; ++i) v |= static_cast<u64>(src[pos + i]) << (i * 8);
    out = v;
    pos += 8;
    return true;
}

static bool ReadVarint32(std::span<const u8> src, usize& pos, u32& out) noexcept {
    u32 val = 0;
    for (usize i = 0; i < 5 && pos < src.size(); ++i) {
        const u8 b = src[pos++];
        if (i == 4 && b > 0x0Fu) return false;
        val |= static_cast<u32>(b & 0x7Fu) << (i * 7);
        if ((b & 0x80u) == 0u) {
            out = val;
            return true;
        }
    }
    return false;
}

[[nodiscard]] static std::string EncodeBase64(std::span<const u8> bytes) {
    static constexpr char kTab[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    out.reserve(((bytes.size() + 2u) / 3u) * 4u);
    for (usize i = 0; i < bytes.size(); i += 3u) {
        const u32 b0 = bytes[i];
        const u32 b1 = (i + 1u < bytes.size()) ? bytes[i + 1u] : 0u;
        const u32 b2 = (i + 2u < bytes.size()) ? bytes[i + 2u] : 0u;
        const u32 n = (b0 << 16) | (b1 << 8) | b2;
        out.push_back(kTab[(n >> 18) & 63u]);
        out.push_back(kTab[(n >> 12) & 63u]);
        out.push_back((i + 1u < bytes.size()) ? kTab[(n >> 6) & 63u] : '=');
        out.push_back((i + 2u < bytes.size()) ? kTab[n & 63u] : '=');
    }
    return out;
}

[[nodiscard]] static bool DecodeBase64(std::string_view text, std::vector<u8>& out) {
    out.clear();
    if ((text.size() % 4u) != 0u) return false;
    auto val = [](char c) noexcept -> int {
        if (c >= 'A' && c <= 'Z') return c - 'A';
        if (c >= 'a' && c <= 'z') return 26 + (c - 'a');
        if (c >= '0' && c <= '9') return 52 + (c - '0');
        if (c == '+') return 62;
        if (c == '/') return 63;
        return -1;
    };
    out.reserve((text.size() / 4u) * 3u);
    for (usize i = 0; i < text.size(); i += 4u) {
        const int c0 = val(text[i]);
        const int c1 = val(text[i + 1u]);
        if (c0 < 0 || c1 < 0) return false;
        const bool pad2 = (text[i + 2u] == '=');
        const bool pad3 = (text[i + 3u] == '=');
        const int c2 = pad2 ? 0 : val(text[i + 2u]);
        const int c3 = pad3 ? 0 : val(text[i + 3u]);
        if (c2 < 0 || c3 < 0) return false;
        if (pad2 && !pad3) return false;
        const u32 n = (static_cast<u32>(c0) << 18) | (static_cast<u32>(c1) << 12) |
                      (static_cast<u32>(c2) << 6) | static_cast<u32>(c3);
        out.push_back(static_cast<u8>((n >> 16) & 0xFFu));
        if (!pad2) out.push_back(static_cast<u8>((n >> 8) & 0xFFu));
        if (!pad3) out.push_back(static_cast<u8>(n & 0xFFu));
    }
    return true;
}

} // namespace spatial_blob_detail

PaletteLayerStorage::PaletteLayerStorage(usize cell_count, u32 fill_value) {
    Init(cell_count, fill_value);
}

void PaletteLayerStorage::Init(usize cell_count, u32 fill_value) {
    cell_count_ = cell_count;
    mode_ = PaletteStorageMode::UNIFORM;
    uniform_val_ = fill_value;
    palette_.clear();
    indices8_.clear();
    direct32_.clear();
}

u32 PaletteLayerStorage::Get(usize idx) const noexcept {
    if (idx >= cell_count_) return 0u;
    switch (mode_) {
        case PaletteStorageMode::UNIFORM:
            return uniform_val_;
        case PaletteStorageMode::PALETTE_8: {
            const u8 pid = indices8_[idx];
            return pid < palette_.size() ? palette_[pid] : 0u;
        }
        case PaletteStorageMode::DIRECT_32:
            return direct32_[idx];
    }
    return 0u;
}

bool PaletteLayerStorage::Set(usize idx, u32 val) {
    if (idx >= cell_count_) return false;
    const u32 current = Get(idx);
    if (current == val) return false;

    if (mode_ == PaletteStorageMode::UNIFORM) {
        palette_.clear();
        palette_.push_back(uniform_val_);
        palette_.push_back(val);
        indices8_.assign(cell_count_, 0u);
        indices8_[idx] = 1u;
        mode_ = PaletteStorageMode::PALETTE_8;
        return true;
    }

    if (mode_ == PaletteStorageMode::PALETTE_8) {
        for (usize p = 0; p < palette_.size(); ++p) {
            if (palette_[p] == val) {
                indices8_[idx] = static_cast<u8>(p);
                return true;
            }
        }
        if (palette_.size() < 256u) {
            const u8 new_pid = static_cast<u8>(palette_.size());
            palette_.push_back(val);
            indices8_[idx] = new_pid;
            return true;
        }
        direct32_.resize(cell_count_);
        for (usize i = 0; i < cell_count_; ++i) {
            direct32_[i] = palette_[indices8_[i]];
        }
        direct32_[idx] = val;
        palette_.clear();
        indices8_.clear();
        indices8_.shrink_to_fit();
        mode_ = PaletteStorageMode::DIRECT_32;
        return true;
    }

    direct32_[idx] = val;
    return true;
}

void PaletteLayerStorage::CompactPalette() {
    if (cell_count_ == 0 || mode_ == PaletteStorageMode::UNIFORM) return;
    if (mode_ == PaletteStorageMode::PALETTE_8) {
        // One-based remapping leaves zero free for unseen entries, including slot 255.
        std::array<u16, 256> remap{};
        std::array<u32, 256> compact{};
        u16 used = 0;
        for (auto& index : indices8_) {
            auto& mapped = remap[index];
            if (!mapped) {
                compact[used] = palette_[index];
                mapped = ++used;
            }
            index = static_cast<u8>(mapped - 1u);
        }
        if (used == 1) Init(cell_count_, compact[0]);
        else palette_.assign(compact.begin(), compact.begin() + used);
        return;
    }
    std::vector<u32> flat;
    MaterializeFlat(flat);
    LoadFromFlat(flat);
}

void PaletteLayerStorage::MaterializeFlat(std::vector<u32>& out) const {
    out.resize(cell_count_);
    if (mode_ == PaletteStorageMode::UNIFORM) {
        std::fill(out.begin(), out.end(), uniform_val_);
    } else if (mode_ == PaletteStorageMode::PALETTE_8) {
        for (usize i = 0; i < cell_count_; ++i) {
            out[i] = palette_[indices8_[i]];
        }
    } else {
        out = direct32_;
    }
}

void PaletteLayerStorage::LoadFromFlat(std::span<const u32> src) {
    cell_count_ = src.size();
    if (cell_count_ == 0) {
        Init(0, 0);
        return;
    }
    std::vector<u32> unique_vals;
    std::unordered_map<u32, u8> val_to_pid;
    bool exceeds_8bit = false;
    for (usize i = 0; i < src.size(); ++i) {
        const u32 v = src[i];
        if (i && src[i - 1] == v) continue;
        if (!val_to_pid.contains(v)) {
            if (unique_vals.size() >= 256u) {
                exceeds_8bit = true;
                break;
            }
            const u8 pid = static_cast<u8>(unique_vals.size());
            unique_vals.push_back(v);
            val_to_pid.emplace(v, pid);
        }
    }
    if (!exceeds_8bit && unique_vals.size() == 1u) {
        Init(cell_count_, unique_vals[0]);
        return;
    }
    if (!exceeds_8bit) {
        mode_ = PaletteStorageMode::PALETTE_8;
        palette_ = std::move(unique_vals);
        indices8_.resize(cell_count_);
        u8 pid = 0;
        for (usize i = 0; i < cell_count_; ++i) {
            if (i == 0 || src[i] != src[i - 1]) pid = val_to_pid.at(src[i]);
            indices8_[i] = pid;
        }
        direct32_.clear();
        direct32_.shrink_to_fit();
        return;
    }
    mode_ = PaletteStorageMode::DIRECT_32;
    direct32_.assign(src.begin(), src.end());
    palette_.clear();
    indices8_.clear();
    indices8_.shrink_to_fit();
}

void SpatialPartitionRecord::ClearDirtyTracking() noexcept {
    dirty_subregion_mask = 0;
    dirty_border_faces = 0;
    if (state == SpatialPartitionLifecycleState::LOADED_DIRTY) {
        state = SpatialPartitionLifecycleState::LOADED_CLEAN;
    }
}

void SpatialPartitionRecord::PushEdit(u16 linear_index, SpatialFieldLayer layer, u32 value) {
    if (edit_history.size() >= kMaxEditHistory) {
        evicted_through_rev = (std::max)(evicted_through_rev, edit_history.front().partition_rev);
        edit_history.erase(edit_history.begin());
    }
    edit_history.push_back(SpatialCellEdit{
        revision, linear_index, static_cast<u8>(layer), value});
}

bool SpatialPartitionRecord::CollectEditsSince(
    u64 client_acked_rev,
    std::vector<SpatialCellEdit>& out
) const {
    out.clear();
    if (client_acked_rev == 0 || client_acked_rev > revision) return false;
    if (client_acked_rev == revision) return true;
    if (client_acked_rev < evicted_through_rev) return false;

    std::map<u32, SpatialCellEdit> latest;
    for (const auto& e : edit_history) {
        if (e.partition_rev > client_acked_rev && e.partition_rev <= revision) {
            const u32 key = (static_cast<u32>(e.layer) << 16) | static_cast<u32>(e.linear_index);
            latest[key] = e;
        }
    }
    if (latest.empty()) return false;
    out.reserve(latest.size());
    for (const auto& [_, e] : latest) {
        out.push_back(e);
    }
    return true;
}

ErrorCode PartitionPaletteRleCodec::EncodePartition(
    std::span<const u32> cells,
    std::vector<u8>& out_bytes
) {
    std::vector<u8> buf;
    spatial_blob_detail::AppendU32LE(buf, kMagic);
    spatial_blob_detail::AppendPaletteRuns(cells, buf);
    const u32 crc = protocol::Spec26CRC32::Compute(buf);
    spatial_blob_detail::AppendU32LE(buf, crc);
    out_bytes.swap(buf);
    return ErrorCode::SUCCESS;
}

ErrorCode PartitionPaletteRleCodec::DecodePartition(
    std::span<const u8> encoded,
    usize expected_cells,
    std::vector<u32>& out_cells
) {
    if (encoded.size() < 8u) return ErrorCode::ERR_WAL_REPLAY_CORRUPTED;
    const auto payload = encoded.first(encoded.size() - 4u);
    u32 expected_crc = 0;
    usize cpos = encoded.size() - 4u;
    if (!spatial_blob_detail::ReadU32LE(encoded, cpos, expected_crc) ||
        protocol::Spec26CRC32::Compute(payload) != expected_crc) {
        return ErrorCode::ERR_WAL_CRC_MISMATCH;
    }
    usize pos = 0;
    u32 magic = 0;
    if (!spatial_blob_detail::ReadU32LE(payload, pos, magic) || magic != kMagic) {
        return ErrorCode::ERR_WAL_REPLAY_CORRUPTED;
    }
    u32 cell_count = 0, palette_size = 0;
    if (!spatial_blob_detail::ReadVarint32(payload, pos, cell_count) ||
        (expected_cells != 0u && cell_count != expected_cells) ||
        !spatial_blob_detail::ReadVarint32(payload, pos, palette_size) ||
        palette_size > cell_count + 1u) {
        return ErrorCode::ERR_WAL_REPLAY_CORRUPTED;
    }
    std::vector<u32> palette(palette_size);
    for (u32 p = 0; p < palette_size; ++p) {
        if (!spatial_blob_detail::ReadVarint32(payload, pos, palette[p])) {
            return ErrorCode::ERR_WAL_REPLAY_CORRUPTED;
        }
    }
    std::vector<u32> out;
    out.reserve(cell_count);
    while (pos < payload.size()) {
        u32 pid = 0, run = 0;
        if (!spatial_blob_detail::ReadVarint32(payload, pos, pid) || pid >= palette_size ||
            !spatial_blob_detail::ReadVarint32(payload, pos, run) || run == 0u ||
            out.size() + run > cell_count) {
            return ErrorCode::ERR_WAL_REPLAY_CORRUPTED;
        }
        out.insert(out.end(), run, palette[pid]);
    }
    if (out.size() != cell_count) return ErrorCode::ERR_WAL_REPLAY_CORRUPTED;
    out_cells.swap(out);
    return ErrorCode::SUCCESS;
}

std::string EncodeSpatialPartitionBlobBase64(const SpatialPartitionRecord& partition) {
    std::vector<u8> buf;
    spatial_blob_detail::AppendU32LE(buf, kSpatialPartitionBlobMagic);
    spatial_blob_detail::AppendU32LE(buf, static_cast<u32>(partition.coord.cx));
    spatial_blob_detail::AppendU32LE(buf, static_cast<u32>(partition.coord.cy));
    spatial_blob_detail::AppendU32LE(buf, static_cast<u32>(partition.coord.cz));
    spatial_blob_detail::AppendU64LE(buf, partition.revision);
    buf.push_back(partition.modified_from_procedural ? 1u : 0u);

    u8 layer_mask = 0;
    for (usize l = 0; l < kSpatialLayerCount; ++l) {
        if (!partition.layers[l].IsAllZero()) {
            layer_mask |= static_cast<u8>(1u << l);
        }
    }
    buf.push_back(layer_mask);

    std::vector<u32> flat;
    for (usize l = 0; l < kSpatialLayerCount; ++l) {
        if ((layer_mask & static_cast<u8>(1u << l)) == 0u) continue;
        partition.layers[l].MaterializeFlat(flat);
        spatial_blob_detail::AppendPaletteRuns(flat, buf);
    }
    const u32 crc = protocol::Spec26CRC32::Compute(buf);
    spatial_blob_detail::AppendU32LE(buf, crc);
    return spatial_blob_detail::EncodeBase64(buf);
}

bool DecodeSpatialPartitionBlobBase64(
    std::string_view b64,
    usize cells_per_partition,
    SpatialPartitionRecord& out
) {
    std::vector<u8> raw;
    if (!spatial_blob_detail::DecodeBase64(b64, raw) || raw.size() < 26u) return false;
    const auto payload = std::span<const u8>(raw.data(), raw.size() - 4u);
    usize crc_pos = raw.size() - 4u;
    u32 expected_crc = 0;
    if (!spatial_blob_detail::ReadU32LE(raw, crc_pos, expected_crc) ||
        protocol::Spec26CRC32::Compute(payload) != expected_crc) {
        return false;
    }
    usize pos = 0;
    u32 magic = 0, ucx = 0, ucy = 0, ucz = 0;
    u64 rev = 0;
    if (!spatial_blob_detail::ReadU32LE(payload, pos, magic) || magic != kSpatialPartitionBlobMagic ||
        !spatial_blob_detail::ReadU32LE(payload, pos, ucx) ||
        !spatial_blob_detail::ReadU32LE(payload, pos, ucy) ||
        !spatial_blob_detail::ReadU32LE(payload, pos, ucz) ||
        !spatial_blob_detail::ReadU64LE(payload, pos, rev) ||
        pos + 2u > payload.size()) {
        return false;
    }

    SpatialPartitionRecord cand;
    cand.coord = {static_cast<i32>(ucx), static_cast<i32>(ucy), static_cast<i32>(ucz)};
    cand.revision = (std::max<u64>)(1ULL, rev);
    cand.synced_runtime_revision = cand.revision;
    cand.modified_from_procedural = (payload[pos++] != 0u);
    cand.state = cand.modified_from_procedural
        ? SpatialPartitionLifecycleState::LOADED_DIRTY
        : SpatialPartitionLifecycleState::LOADED_CLEAN;
    const u8 layer_mask = payload[pos++];
    for (usize l = 0; l < kSpatialLayerCount; ++l) {
        cand.layers[l].Init(cells_per_partition, 0u);
        if ((layer_mask & static_cast<u8>(1u << l)) == 0u) continue;
        u32 n_cells = 0, pal_size = 0;
        if (!spatial_blob_detail::ReadVarint32(payload, pos, n_cells) ||
            n_cells != cells_per_partition ||
            !spatial_blob_detail::ReadVarint32(payload, pos, pal_size) ||
            pal_size == 0u || pal_size > n_cells) {
            return false;
        }
        std::vector<u32> palette(pal_size);
        for (u32 p = 0; p < pal_size; ++p) {
            if (!spatial_blob_detail::ReadVarint32(payload, pos, palette[p])) return false;
        }
        std::vector<u32> flat;
        flat.reserve(n_cells);
        while (flat.size() < n_cells) {
            u32 pid = 0, run = 0;
            if (!spatial_blob_detail::ReadVarint32(payload, pos, pid) || pid >= pal_size ||
                !spatial_blob_detail::ReadVarint32(payload, pos, run) || run == 0u ||
                flat.size() + run > n_cells) {
                return false;
            }
            flat.insert(flat.end(), run, palette[pid]);
        }
        cand.layers[l].LoadFromFlat(flat);
    }
    if (pos != payload.size()) return false;
    out = std::move(cand);
    return true;
}

PartitionedSpatialField::PartitionedSpatialField(
    i32 partition_sx, i32 partition_sy, i32 partition_sz
) noexcept {
    ConfigureDimensions(partition_sx, partition_sy, partition_sz);
}

void PartitionedSpatialField::ConfigureDimensions(
    i32 partition_sx, i32 partition_sy, i32 partition_sz
) noexcept {
    partition_sx_ = std::clamp(partition_sx, 4, kMaxPartitionAxis);
    partition_sy_ = std::clamp(partition_sy, 4, kMaxPartitionAxis);
    partition_sz_ = std::clamp(partition_sz, 1, kMaxPartitionAxis);
    while (static_cast<u64>(partition_sx_) * static_cast<u64>(partition_sy_) *
               static_cast<u64>(partition_sz_) > kMaxCellsPerPartition) {
        if (partition_sy_ > 4) --partition_sy_;
        else if (partition_sx_ > 4) --partition_sx_;
        else if (partition_sz_ > 1) --partition_sz_;
        else break;
    }
    is_3d_ = (partition_sz_ > 1);
}

ErrorCode PartitionedSpatialField::TryConfigureDimensions(
    i32 partition_sx, i32 partition_sy, i32 partition_sz, std::string* error_message
) {
    if (partition_sx < 4 || partition_sx > kMaxPartitionAxis ||
        partition_sy < 4 || partition_sy > kMaxPartitionAxis ||
        partition_sz < 1 || partition_sz > kMaxPartitionAxis) {
        if (error_message) {
            *error_message = "Spatial partition axis out of range (sx/sy in [4,256], sz in [1,256])";
        }
        return ErrorCode::ERR_DRIVER_INVALID_CONTEXT;
    }
    const u64 cells = static_cast<u64>(partition_sx) *
                      static_cast<u64>(partition_sy) *
                      static_cast<u64>(partition_sz);
    if (cells > kMaxCellsPerPartition) {
        if (error_message) {
            *error_message = "Spatial partition cell volume exceeds u16 linear index limit (65535)";
        }
        return ErrorCode::ERR_DRIVER_INVALID_CONTEXT;
    }
    partition_sx_ = partition_sx;
    partition_sy_ = partition_sy;
    partition_sz_ = partition_sz;
    is_3d_ = (partition_sz_ > 1);
    return ErrorCode::SUCCESS;
}

usize PartitionedSpatialField::DirtyPartitionCount() const noexcept {
    usize c = 0;
    for (const auto& [_, rec] : partitions_) {
        if (rec.modified_from_procedural || rec.state == SpatialPartitionLifecycleState::LOADED_DIRTY) ++c;
    }
    return c;
}

void PartitionedSpatialField::Clear() {
    partitions_.clear();
    observer_windows_.clear();
    current_tick_ = 0;
}

void PartitionedSpatialField::AdvanceTickCounter(u64 delta) noexcept {
    current_tick_ += delta;
}

void PartitionedSpatialField::SetGenerator(PartitionGeneratorFn fn) {
    generator_ = std::move(fn);
}

i32 PartitionedSpatialField::DivFloor(i32 a, i32 b) noexcept {
    const i32 q = a / b;
    const i32 r = a % b;
    return (r != 0 && ((r < 0) != (b < 0))) ? (q - 1) : q;
}

SpatialPartitionCoord3D PartitionedSpatialField::WorldToPartition(i32 wx, i32 wy, i32 wz) const noexcept {
    return SpatialPartitionCoord3D{
        DivFloor(wx, partition_sx_),
        DivFloor(wy, partition_sy_),
        is_3d_ ? DivFloor(wz, partition_sz_) : 0
    };
}

std::tuple<SpatialPartitionCoord3D, u16, u16, u16, u16> PartitionedSpatialField::Locate(
    i32 wx, i32 wy, i32 wz
) const noexcept {
    const SpatialPartitionCoord3D cc = WorldToPartition(wx, wy, wz);
    const u16 lx = static_cast<u16>(wx - cc.cx * partition_sx_);
    const u16 ly = static_cast<u16>(wy - cc.cy * partition_sy_);
    const u16 lz = is_3d_ ? static_cast<u16>(wz - cc.cz * partition_sz_) : 0u;
    return {cc, lx, ly, lz, LinearIndex(lx, ly, lz)};
}

const SpatialPartitionRecord* PartitionedSpatialField::FindPartition(SpatialPartitionCoord3D coord) const noexcept {
    if (!is_3d_) coord.cz = 0;
    const auto it = partitions_.find(coord);
    return it == partitions_.end() ? nullptr : &it->second;
}

SpatialPartitionRecord* PartitionedSpatialField::FindPartitionMutable(SpatialPartitionCoord3D coord) noexcept {
    if (!is_3d_) coord.cz = 0;
    const auto it = partitions_.find(coord);
    return it == partitions_.end() ? nullptr : &it->second;
}

SpatialPartitionRecord& PartitionedSpatialField::EnsurePartition(SpatialPartitionCoord3D coord) {
    if (!is_3d_) coord.cz = 0;
    const auto existing = partitions_.find(coord);
    if (existing != partitions_.end()) {
        existing->second.last_access_tick = current_tick_;
        return existing->second;
    }
    SpatialPartitionRecord rec;
    rec.coord = coord;
    rec.state = SpatialPartitionLifecycleState::LOADED_CLEAN;
    rec.revision = 1;
    rec.last_access_tick = current_tick_;
    const usize n = CellsPerPartition();
    for (auto& layer : rec.layers) layer.Init(n, 0u);
    if (generator_) {
        generator_(coord, rec);
        for (auto& layer : rec.layers) layer.CompactPalette();
    }
    rec.modified_from_procedural = false;
    rec.state = SpatialPartitionLifecycleState::LOADED_CLEAN;
    rec.dirty_subregion_mask = 0;
    rec.dirty_border_faces = 0;
    rec.edit_history.clear();
    return partitions_.emplace(coord, std::move(rec)).first->second;
}

void PartitionedSpatialField::InstallLoadedPartition(SpatialPartitionRecord rec) {
    if (!is_3d_) rec.coord.cz = 0;
    rec.last_access_tick = current_tick_;
    const auto existing = partitions_.find(rec.coord);
    if (existing != partitions_.end()) {
        rec.pin_count = existing->second.pin_count;
        rec.observer_pin_count = existing->second.observer_pin_count;
        existing->second = std::move(rec);
    } else {
        partitions_.emplace(rec.coord, std::move(rec));
    }
}

u32 PartitionedSpatialField::PeekCell(i32 wx, i32 wy, i32 wz, SpatialFieldLayer layer) const noexcept {
    const auto [cc, lx, ly, lz, lin] = Locate(wx, wy, wz);
    (void)lx; (void)ly; (void)lz;
    const auto it = partitions_.find(cc);
    if (it == partitions_.end()) return 0u;
    return it->second.layers[static_cast<usize>(layer)].Get(lin);
}

u32 PartitionedSpatialField::GetCell(i32 wx, i32 wy, i32 wz, SpatialFieldLayer layer) {
    const auto [cc, lx, ly, lz, lin] = Locate(wx, wy, wz);
    (void)lx; (void)ly; (void)lz;
    auto& rec = EnsurePartition(cc);
    return rec.layers[static_cast<usize>(layer)].Get(lin);
}

bool PartitionedSpatialField::SetCell(
    i32 wx,
    i32 wy,
    i32 wz,
    SpatialFieldLayer layer,
    u32 value,
    bool mark_modified
) {
    const auto [cc, lx, ly, lz, lin] = Locate(wx, wy, wz);
    auto& rec = EnsurePartition(cc);
    const usize lidx = static_cast<usize>(layer);
    if (!rec.layers[lidx].Set(lin, value)) {
        return false;
    }
    ++rec.revision;
    rec.last_access_tick = current_tick_;
    rec.active_simulation = true;
    if (mark_modified) {
        rec.modified_from_procedural = true;
        rec.state = SpatialPartitionLifecycleState::LOADED_DIRTY;
    }

    const u32 sx_bin = (std::min<u32>)(3u, (static_cast<u32>(lx) * 4u) / static_cast<u32>(partition_sx_));
    const u32 sy_bin = (std::min<u32>)(3u, (static_cast<u32>(ly) * 4u) / static_cast<u32>(partition_sy_));
    const u32 sz_bin = is_3d_ ? (std::min<u32>)(3u, (static_cast<u32>(lz) * 4u) / static_cast<u32>(partition_sz_)) : 0u;
    const u32 sub_bit = (sz_bin << 4) | (sy_bin << 2) | sx_bin;
    rec.dirty_subregion_mask |= (1ULL << sub_bit);

    u8 border_mask = 0;
    if (lx == 0) border_mask |= 0x01u;
    if (static_cast<i32>(lx) == partition_sx_ - 1) border_mask |= 0x02u;
    if (ly == 0) border_mask |= 0x04u;
    if (static_cast<i32>(ly) == partition_sy_ - 1) border_mask |= 0x08u;
    if (is_3d_ && lz == 0) border_mask |= 0x10u;
    if (is_3d_ && static_cast<i32>(lz) == partition_sz_ - 1) border_mask |= 0x20u;
    rec.dirty_border_faces |= border_mask;
    rec.PushEdit(lin, layer, value);

    if (border_mask & 0x01u) WakePartitionIfLoaded({cc.cx - 1, cc.cy, cc.cz});
    if (border_mask & 0x02u) WakePartitionIfLoaded({cc.cx + 1, cc.cy, cc.cz});
    if (border_mask & 0x04u) WakePartitionIfLoaded({cc.cx, cc.cy - 1, cc.cz});
    if (border_mask & 0x08u) WakePartitionIfLoaded({cc.cx, cc.cy + 1, cc.cz});
    if (is_3d_ && (border_mask & 0x10u)) WakePartitionIfLoaded({cc.cx, cc.cy, cc.cz - 1});
    if (is_3d_ && (border_mask & 0x20u)) WakePartitionIfLoaded({cc.cx, cc.cy, cc.cz + 1});
    return true;
}

bool PartitionedSpatialField::AcquirePin(SpatialPartitionCoord3D coord) {
    if (!is_3d_) coord.cz = 0;
    auto& rec = EnsurePartition(coord);
    ++rec.pin_count;
    return true;
}

bool PartitionedSpatialField::ReleasePin(SpatialPartitionCoord3D coord) noexcept {
    if (!is_3d_) coord.cz = 0;
    const auto it = partitions_.find(coord);
    if (it == partitions_.end() || it->second.pin_count == 0) return false;
    --it->second.pin_count;
    return true;
}

SpatialWindowDiff PartitionedSpatialField::UpdateObserverWindow(
    u64 observer_id,
    SpatialPartitionCoord3D center,
    i32 rxz,
    i32 ry
) {
    if (!is_3d_) {
        center.cz = 0;
        ry = (std::max)(0, ry);
    }
    rxz = (std::max)(0, rxz);
    ry = (std::max)(0, ry);
    const i32 rz = is_3d_ ? rxz : 0;

    std::unordered_set<SpatialPartitionCoord3D, SpatialPartitionCoord3DHash> desired;
    if (is_3d_) {
        for (i32 dy = -ry; dy <= ry; ++dy) {
            for (i32 dz = -rz; dz <= rz; ++dz) {
                for (i32 dx = -rxz; dx <= rxz; ++dx) {
                    desired.insert(SpatialPartitionCoord3D{center.cx + dx, center.cy + dy, center.cz + dz});
                }
            }
        }
    } else {
        for (i32 dy = -ry; dy <= ry; ++dy) {
            for (i32 dx = -rxz; dx <= rxz; ++dx) {
                desired.insert(SpatialPartitionCoord3D{center.cx + dx, center.cy + dy, 0});
            }
        }
    }

    auto& prev = observer_windows_[observer_id];
    SpatialWindowDiff diff;
    for (const auto& cc : desired) {
        if (prev.contains(cc)) {
            diff.maintain_partitions.push_back(cc);
            EnsurePartition(cc);
        } else {
            diff.enter_partitions.push_back(cc);
            auto& rec = EnsurePartition(cc);
            ++rec.observer_pin_count;
        }
    }
    for (const auto& cc : prev) {
        if (!desired.contains(cc)) {
            diff.leave_partitions.push_back(cc);
            if (auto it = partitions_.find(cc); it != partitions_.end() && it->second.observer_pin_count > 0) {
                --it->second.observer_pin_count;
            }
        }
    }
    prev = std::move(desired);
    return diff;
}

void PartitionedSpatialField::RemoveObserver(u64 observer_id) noexcept {
    const auto it = observer_windows_.find(observer_id);
    if (it == observer_windows_.end()) return;
    for (const auto& cc : it->second) {
        if (auto cit = partitions_.find(cc); cit != partitions_.end() && cit->second.observer_pin_count > 0) {
            --cit->second.observer_pin_count;
        }
    }
    observer_windows_.erase(it);
}

usize PartitionedSpatialField::EvictUnpinnedCleanPartitions(usize max_keep) {
    std::vector<std::pair<u64, SpatialPartitionCoord3D>> candidates;
    for (const auto& [cc, rec] : partitions_) {
        if (rec.TotalPins() == 0u && !rec.modified_from_procedural && !rec.active_simulation) {
            candidates.emplace_back(rec.last_access_tick, cc);
        }
    }
    std::sort(candidates.begin(), candidates.end(), [](const auto& a, const auto& b) {
        return a.first < b.first;
    });
    usize evicted = 0;
    for (const auto& [_, cc] : candidates) {
        if (partitions_.size() <= max_keep) break;
        partitions_.erase(cc);
        ++evicted;
    }
    return evicted;
}

usize PartitionedSpatialField::EvictUnpinnedPersistedPartitions() {
    std::vector<SpatialPartitionCoord3D> to_erase;
    for (const auto& [cc, rec] : partitions_) {
        if (rec.TotalPins() != 0u || rec.active_simulation) continue;
        if (!rec.modified_from_procedural || rec.synced_runtime_revision == rec.revision) {
            to_erase.push_back(cc);
        }
    }
    for (const auto& cc : to_erase) partitions_.erase(cc);
    return to_erase.size();
}

void PartitionedSpatialField::SyncFromFluidSolver(
    const ChunkedVoxelFluidSolver& solver,
    std::span<const VoxelFluidKey> keys
) {
    for (const auto& k : keys) {
        const auto fc = solver.GetFluid(k.x, k.y, k.z);
        static_cast<void>(SetCell(k.x, k.y, is_3d_ ? k.z : 0, SpatialFieldLayer::LAYER_2,
            PackFluidCell(fc.fluid_id, fc.level), true));
    }
}

void PartitionedSpatialField::ExportToFluidSolver(ChunkedVoxelFluidSolver& solver) const {
    for (const auto& [cc, rec] : partitions_) {
        if (rec.layers[static_cast<usize>(SpatialFieldLayer::LAYER_2)].IsAllZero()) continue;
        const i32 bx = cc.cx * partition_sx_;
        const i32 by = cc.cy * partition_sy_;
        const i32 bz = cc.cz * partition_sz_;
        for (i32 lz = 0; lz < partition_sz_; ++lz) {
            for (i32 ly = 0; ly < partition_sy_; ++ly) {
                for (i32 lx = 0; lx < partition_sx_; ++lx) {
                    const u32 packed = rec.layers[static_cast<usize>(SpatialFieldLayer::LAYER_2)].Get(
                        LinearIndex(static_cast<u16>(lx), static_cast<u16>(ly), static_cast<u16>(lz)));
                    const u16 fid = UnpackFluidId(packed);
                    const u8 lvl = UnpackFluidLevel(packed);
                    if (fid != 0 && lvl > 0) {
                        solver.SetFluid(bx + lx, by + ly, is_3d_ ? (bz + lz) : 0, fid, lvl);
                    }
                }
            }
        }
    }
}

VoxelSampler3D PartitionedSpatialField::MakeSampler3D(CellSolidFn is_solid_cell) const {
    return [this, solid_fn = std::move(is_solid_cell)](i32 wx, i32 wy, i32 wz) -> VoxelCellInfo {
        VoxelCellInfo info{};
        const u32 fg = PeekCell(wx, wy, wz, SpatialFieldLayer::LAYER_0);
        if (fg != 0u && (!solid_fn || solid_fn(fg))) {
            info.solidity = VoxelSolidity::SOLID;
            info.material_id = fg;
            return info;
        }
        const u32 fl = PeekCell(wx, wy, wz, SpatialFieldLayer::LAYER_2);
        if (UnpackFluidId(fl) != 0u && UnpackFluidLevel(fl) > 0u) {
            info.solidity = VoxelSolidity::FLUID;
            info.material_id = UnpackFluidId(fl);
        }
        return info;
    };
}

VoxelSampler2D PartitionedSpatialField::MakeSampler2D(CellSampler2DFn mapper) const {
    return [this, mapper = std::move(mapper)](i32 wx, i32 wy) -> VoxelCellInfo {
        const u32 fg = PeekCell(wx, wy, 0, SpatialFieldLayer::LAYER_0);
        const u32 fl = PeekCell(wx, wy, 0, SpatialFieldLayer::LAYER_2);
        if (mapper) return mapper(fg, fl);
        VoxelCellInfo info{};
        if (fg != 0u) {
            info.solidity = VoxelSolidity::SOLID;
            info.material_id = fg;
            return info;
        }
        if (UnpackFluidId(fl) != 0u && UnpackFluidLevel(fl) > 0u) {
            info.solidity = VoxelSolidity::FLUID;
            info.material_id = UnpackFluidId(fl);
        }
        return info;
    };
}

SpatialRaycastHit3D PartitionedSpatialField::CastSegment3D(
    float3 start,
    float3 end,
    const std::function<bool(i32 x, i32 y, i32 z)>& is_solid
) {
    SpatialRaycastHit3D out;
    if (!is_solid ||
        !std::isfinite(start.x) || !std::isfinite(start.y) || !std::isfinite(start.z) ||
        !std::isfinite(end.x) || !std::isfinite(end.y) || !std::isfinite(end.z)) {
        return out;
    }
    const float3 delta = end - start;
    const f32 max_dist = Length(delta);
    if (max_dist <= 1e-7f) {
        const i32 vx = static_cast<i32>(std::floor(start.x));
        const i32 vy = static_cast<i32>(std::floor(start.y));
        const i32 vz = static_cast<i32>(std::floor(start.z));
        if (is_solid(vx, vy, vz)) {
            out.hit = true;
            out.cell_x = out.prev_x = vx;
            out.cell_y = out.prev_y = vy;
            out.cell_z = out.prev_z = vz;
            out.hit_point = start;
        }
        return out;
    }
    const float3 d = delta / max_dist;
    i32 x = static_cast<i32>(std::floor(start.x));
    i32 y = static_cast<i32>(std::floor(start.y));
    i32 z = static_cast<i32>(std::floor(start.z));
    if (is_solid(x, y, z)) {
        out.hit = true;
        out.cell_x = out.prev_x = x;
        out.cell_y = out.prev_y = y;
        out.cell_z = out.prev_z = z;
        out.hit_point = start;
        return out;
    }
    const i32 step_x = d.x > 0.0f ? 1 : (d.x < 0.0f ? -1 : 0);
    const i32 step_y = d.y > 0.0f ? 1 : (d.y < 0.0f ? -1 : 0);
    const i32 step_z = d.z > 0.0f ? 1 : (d.z < 0.0f ? -1 : 0);
    const f32 inf = (std::numeric_limits<f32>::infinity)();
    const f32 td_x = step_x != 0 ? std::abs(1.0f / d.x) : inf;
    const f32 td_y = step_y != 0 ? std::abs(1.0f / d.y) : inf;
    const f32 td_z = step_z != 0 ? std::abs(1.0f / d.z) : inf;
    auto init_t = [inf](f32 o, f32 c, i32 cell, i32 step) -> f32 {
        if (step == 0) return inf;
        return (static_cast<f32>(step > 0 ? (cell + 1) : cell) - o) / c;
    };
    f32 tmax_x = init_t(start.x, d.x, x, step_x);
    f32 tmax_y = init_t(start.y, d.y, y, step_y);
    f32 tmax_z = init_t(start.z, d.z, z, step_z);

    const u32 max_steps = static_cast<u32>(std::ceil(max_dist * 4.0f)) + 8u;
    for (u32 s = 0; s < max_steps; ++s) {
        const i32 px = x, py = y, pz = z;
        f32 dist = 0.0f;
        i32 nx = 0, ny = 0, nz = 0;
        if (tmax_x <= tmax_y && tmax_x <= tmax_z) {
            dist = tmax_x; tmax_x += td_x; x += step_x; nx = -step_x;
        } else if (tmax_y <= tmax_z) {
            dist = tmax_y; tmax_y += td_y; y += step_y; ny = -step_y;
        } else {
            dist = tmax_z; tmax_z += td_z; z += step_z; nz = -step_z;
        }
        if (dist > max_dist) break;
        if (is_solid(x, y, z)) {
            out.hit = true;
            out.cell_x = x; out.cell_y = y; out.cell_z = z;
            out.prev_x = px; out.prev_y = py; out.prev_z = pz;
            out.normal_x = nx; out.normal_y = ny; out.normal_z = nz;
            out.distance = dist;
            out.hit_point = start + d * dist;
            return out;
        }
    }
    return out;
}

SpatialRaycastHit2D PartitionedSpatialField::CastSegment2D(
    float2 start,
    float2 end,
    const std::function<bool(i32 x, i32 y)>& is_solid
) {
    SpatialRaycastHit2D out;
    const auto h3 = CastSegment3D(
        float3{start.x, start.y, 0.5f},
        float3{end.x, end.y, 0.5f},
        [&](i32 x, i32 y, i32) { return is_solid && is_solid(x, y); });
    if (h3.hit) {
        out.hit = true;
        out.cell_x = h3.cell_x; out.cell_y = h3.cell_y;
        out.prev_x = h3.prev_x; out.prev_y = h3.prev_y;
        out.normal_x = h3.normal_x; out.normal_y = h3.normal_y;
        out.distance = h3.distance;
        out.hit_point = {h3.hit_point.x, h3.hit_point.y};
    }
    return out;
}

void PartitionedSpatialField::WakePartitionIfLoaded(SpatialPartitionCoord3D coord) noexcept {
    if (!is_3d_) coord.cz = 0;
    if (auto it = partitions_.find(coord); it != partitions_.end()) {
        it->second.active_simulation = true;
        it->second.last_access_tick = current_tick_;
        if (it->second.state == SpatialPartitionLifecycleState::SLEEPING) {
            it->second.state = it->second.modified_from_procedural
                ? SpatialPartitionLifecycleState::LOADED_DIRTY
                : SpatialPartitionLifecycleState::LOADED_CLEAN;
        }
    }
}

} // namespace worldloom::driver
