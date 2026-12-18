#include <worldloom/external/world_stream_protocol.hpp>

#include <cstring>

namespace worldloom::external {

namespace world_stream_detail {

constexpr usize kFrameOverhead = 10; // magic, version, opcode and CRC32
constexpr usize kVar32Max = 5, kVar64Max = 10;

static void PutU8(std::vector<u8>& out, u8 v) { out.push_back(v); }
static void PutU16(std::vector<u8>& out, u16 v) {
    out.push_back(static_cast<u8>(v & 0xFFu));
    out.push_back(static_cast<u8>((v >> 8) & 0xFFu));
}
static void PutU32(std::vector<u8>& out, u32 v) {
    for (int i = 0; i < 4; ++i) out.push_back(static_cast<u8>((v >> (i * 8)) & 0xFFu));
}
static void PutU64(std::vector<u8>& out, u64 v) {
    for (int i = 0; i < 8; ++i) out.push_back(static_cast<u8>((v >> (i * 8)) & 0xFFu));
}
static bool PutF32(std::vector<u8>& out, f32 v) {
    if (!std::isfinite(v)) return false;
    u32 bits = 0;
    std::memcpy(&bits, &v, sizeof(bits));
    PutU32(out, bits);
    return true;
}
static bool PutF64(std::vector<u8>& out, f64 v) {
    if (!std::isfinite(v)) return false;
    u64 bits = 0;
    std::memcpy(&bits, &v, sizeof(bits));
    PutU64(out, bits);
    return true;
}
static void PutBytes(std::vector<u8>& out, std::span<const u8> bytes) {
    VarintCodec::AppendVarint32(static_cast<u32>(bytes.size()), out);
    out.insert(out.end(), bytes.begin(), bytes.end());
}
static void PutStr(std::vector<u8>& out, std::string_view sv) {
    VarintCodec::AppendVarint32(static_cast<u32>(sv.size()), out);
    out.insert(out.end(), sv.begin(), sv.end());
}

static bool ReadU8(std::span<const u8> in, usize& pos, u8& out) noexcept {
    if (pos >= in.size()) return false;
    out = in[pos++];
    return true;
}
static bool ReadU16(std::span<const u8> in, usize& pos, u16& out) noexcept {
    if (pos + 2 > in.size()) return false;
    out = static_cast<u16>(in[pos]) | (static_cast<u16>(in[pos + 1]) << 8);
    pos += 2;
    return true;
}
static bool ReadU32(std::span<const u8> in, usize& pos, u32& out) noexcept {
    if (pos + 4 > in.size()) return false;
    u32 v = 0;
    for (int i = 0; i < 4; ++i) v |= static_cast<u32>(in[pos + i]) << (i * 8);
    out = v;
    pos += 4;
    return true;
}
static bool ReadU64(std::span<const u8> in, usize& pos, u64& out) noexcept {
    if (pos + 8 > in.size()) return false;
    u64 v = 0;
    for (int i = 0; i < 8; ++i) v |= static_cast<u64>(in[pos + i]) << (i * 8);
    out = v;
    pos += 8;
    return true;
}
static bool ReadF32(std::span<const u8> in, usize& pos, f32& out) noexcept {
    u32 bits = 0;
    if (!ReadU32(in, pos, bits)) return false;
    f32 v = 0.0f;
    std::memcpy(&v, &bits, sizeof(v));
    if (!std::isfinite(v)) return false;
    out = v;
    return true;
}
static bool ReadF64(std::span<const u8> in, usize& pos, f64& out) noexcept {
    u64 bits = 0;
    if (!ReadU64(in, pos, bits)) return false;
    f64 v = 0.0;
    std::memcpy(&v, &bits, sizeof(v));
    if (!std::isfinite(v)) return false;
    out = v;
    return true;
}
static bool ReadVarU32(std::span<const u8> in, usize& pos, u32& out) noexcept {
    const usize nb = VarintCodec::ReadVarint32(in.subspan(pos), out);
    if (nb == 0) return false;
    pos += nb;
    return true;
}
static bool ReadVarU64(std::span<const u8> in, usize& pos, u64& out) noexcept {
    const usize nb = VarintCodec::ReadVarint64(in.subspan(pos), out);
    if (nb == 0) return false;
    pos += nb;
    return true;
}
static bool ReadVarI32(std::span<const u8> in, usize& pos, i32& out) noexcept {
    u32 zz = 0;
    if (!ReadVarU32(in, pos, zz)) return false;
    out = VarintCodec::DecodeZigZag32(zz);
    return true;
}
static bool ReadVarI64(std::span<const u8> in, usize& pos, i64& out) noexcept {
    u64 zz = 0;
    if (!ReadVarU64(in, pos, zz)) return false;
    out = VarintCodec::DecodeZigZag64(zz);
    return true;
}
static bool ReadBytes(std::span<const u8> in, usize& pos, std::vector<u8>& out) {
    u32 len = 0;
    if (!ReadVarU32(in, pos, len) || pos + len > in.size()) return false;
    out.assign(in.begin() + pos, in.begin() + pos + len);
    pos += len;
    return true;
}
static bool ReadStr(std::span<const u8> in, usize& pos, std::string& out) {
    u32 len = 0;
    if (!ReadVarU32(in, pos, len) || pos + len > in.size()) return false;
    out.assign(reinterpret_cast<const char*>(in.data() + pos), len);
    pos += len;
    return true;
}

static void BeginFrame(std::vector<u8>& buf, WorldStreamFrameType type) {
    buf.clear();
    PutU32(buf, kWorldStreamMagic);
    PutU8(buf, kWorldStreamVersion);
    PutU8(buf, static_cast<u8>(type));
}

static void FinishFrame(std::vector<u8>& buf, std::vector<u8>& out_bytes) {
    const u32 crc = Spec26CRC32::Compute(buf);
    PutU32(buf, crc);
    out_bytes.swap(buf);
}

static ErrorCode UnwrapFrame(
    std::span<const u8> frame,
    std::optional<WorldStreamFrameType> expected_type,
    WorldStreamFrameType& out_type,
    std::span<const u8>& out_body
) noexcept {
    if (frame.size() < 10u) return ErrorCode::ERR_WAL_REPLAY_CORRUPTED;
    const auto payload = frame.first(frame.size() - 4u);
    usize cpos = frame.size() - 4u;
    u32 expected_crc = 0;
    if (!ReadU32(frame, cpos, expected_crc) || Spec26CRC32::Compute(payload) != expected_crc) {
        return ErrorCode::ERR_WAL_CRC_MISMATCH;
    }
    usize pos = 0;
    u32 magic = 0;
    u8 ver = 0, ftype = 0;
    if (!ReadU32(payload, pos, magic) || magic != kWorldStreamMagic ||
        !ReadU8(payload, pos, ver) || ver != kWorldStreamVersion ||
        !ReadU8(payload, pos, ftype)) {
        return ErrorCode::ERR_WAL_REPLAY_CORRUPTED;
    }
    out_type = static_cast<WorldStreamFrameType>(ftype);
    if (expected_type && out_type != *expected_type) {
        return ErrorCode::ERR_WAL_REPLAY_CORRUPTED;
    }
    out_body = payload.subspan(6u);
    return ErrorCode::SUCCESS;
}

} // namespace world_stream_detail

ErrorCode WorldStreamCodec::PeekFrameType(
    std::span<const u8> frame, WorldStreamFrameType& out_type
) noexcept {
    std::span<const u8> body;
    return world_stream_detail::UnwrapFrame(frame, std::nullopt, out_type, body);
}

ErrorCode WorldStreamCodec::EncodeServerHello(const WorldStreamServerHello& msg, std::vector<u8>& out) {
    std::vector<u8> buf;
    world_stream_detail::BeginFrame(buf, WorldStreamFrameType::SERVER_HELLO);
    world_stream_detail::PutU8(buf, msg.is_3d ? 1u : 0u);
    world_stream_detail::PutU16(buf, msg.partition_sx);
    world_stream_detail::PutU16(buf, msg.partition_sy);
    world_stream_detail::PutU16(buf, msg.partition_sz);
    world_stream_detail::PutU16(buf, msg.tick_hz);
    VarintCodec::AppendVarint64(msg.participant_entity_id, buf);
    VarintCodec::AppendVarint64(msg.world_revision, buf);
    VarintCodec::AppendVarint64(VarintCodec::EncodeZigZag64(msg.world_time), buf);
    world_stream_detail::PutU8(buf, msg.view_mode);
    world_stream_detail::PutStr(buf, msg.world_id);
    world_stream_detail::PutStr(buf, msg.branch_id);
    world_stream_detail::FinishFrame(buf, out);
    return ErrorCode::SUCCESS;
}

ErrorCode WorldStreamCodec::DecodeServerHello(std::span<const u8> frame, WorldStreamServerHello& out) {
    WorldStreamFrameType ft{};
    std::span<const u8> body;
    const auto err = world_stream_detail::UnwrapFrame(frame, WorldStreamFrameType::SERVER_HELLO, ft, body);
    if (err != ErrorCode::SUCCESS) return err;
    usize pos = 0;
    u8 d3 = 0;
    WorldStreamServerHello cand;
    if (!world_stream_detail::ReadU8(body, pos, d3) || d3 > 1u ||
        !world_stream_detail::ReadU16(body, pos, cand.partition_sx) ||
        !world_stream_detail::ReadU16(body, pos, cand.partition_sy) ||
        !world_stream_detail::ReadU16(body, pos, cand.partition_sz) ||
        !world_stream_detail::ReadU16(body, pos, cand.tick_hz) ||
        !world_stream_detail::ReadVarU64(body, pos, cand.participant_entity_id) ||
        !world_stream_detail::ReadVarU64(body, pos, cand.world_revision) ||
        !world_stream_detail::ReadVarI64(body, pos, cand.world_time) ||
        !world_stream_detail::ReadU8(body, pos, cand.view_mode) ||
        !world_stream_detail::ReadStr(body, pos, cand.world_id) ||
        !world_stream_detail::ReadStr(body, pos, cand.branch_id) ||
        pos != body.size()) {
        return ErrorCode::ERR_WAL_REPLAY_CORRUPTED;
    }
    cand.is_3d = (d3 != 0u);
    out = std::move(cand);
    return ErrorCode::SUCCESS;
}

ErrorCode WorldStreamCodec::EncodePartitionFullBatch(
    std::span<const WorldStreamPartitionFull> partitions, std::vector<u8>& out
) {
    using namespace world_stream_detail;
    usize capacity = kFrameOverhead + kVar32Max + partitions.size() * (3 * kVar32Max + kVar64Max + 1);
    for (const auto& part : partitions) {
        for (usize layer = 0; layer < part.encoded_layers.size(); ++layer) {
            if (part.layer_mask & (1u << layer)) capacity += kVar32Max + part.encoded_layers[layer].size();
        }
    }
    std::vector<u8> buf;
    buf.reserve(capacity);
    world_stream_detail::BeginFrame(buf, WorldStreamFrameType::PARTITION_FULL_BATCH);
    VarintCodec::AppendVarint32(static_cast<u32>(partitions.size()), buf);
    for (const auto& c : partitions) {
        VarintCodec::AppendVarint32(VarintCodec::EncodeZigZag32(c.cx), buf);
        VarintCodec::AppendVarint32(VarintCodec::EncodeZigZag32(c.cy), buf);
        VarintCodec::AppendVarint32(VarintCodec::EncodeZigZag32(c.cz), buf);
        VarintCodec::AppendVarint64(c.partition_revision, buf);
        world_stream_detail::PutU8(buf, c.layer_mask);
        for (usize l = 0; l < 4u; ++l) {
            if ((c.layer_mask & static_cast<u8>(1u << l)) != 0u) {
                world_stream_detail::PutBytes(buf, c.encoded_layers[l]);
            }
        }
    }
    world_stream_detail::FinishFrame(buf, out);
    return ErrorCode::SUCCESS;
}

ErrorCode WorldStreamCodec::DecodePartitionFullBatch(
    std::span<const u8> frame, std::vector<WorldStreamPartitionFull>& out
) {
    WorldStreamFrameType ft{};
    std::span<const u8> body;
    const auto err = world_stream_detail::UnwrapFrame(frame, WorldStreamFrameType::PARTITION_FULL_BATCH, ft, body);
    if (err != ErrorCode::SUCCESS) return err;
    usize pos = 0;
    u32 count = 0;
    if (!world_stream_detail::ReadVarU32(body, pos, count) || count > 4096u) {
        return ErrorCode::ERR_WAL_REPLAY_CORRUPTED;
    }
    std::vector<WorldStreamPartitionFull> cand(count);
    for (u32 i = 0; i < count; ++i) {
        auto& c = cand[i];
        if (!world_stream_detail::ReadVarI32(body, pos, c.cx) ||
            !world_stream_detail::ReadVarI32(body, pos, c.cy) ||
            !world_stream_detail::ReadVarI32(body, pos, c.cz) ||
            !world_stream_detail::ReadVarU64(body, pos, c.partition_revision) ||
            !world_stream_detail::ReadU8(body, pos, c.layer_mask)) {
            return ErrorCode::ERR_WAL_REPLAY_CORRUPTED;
        }
        for (usize l = 0; l < 4u; ++l) {
            if ((c.layer_mask & static_cast<u8>(1u << l)) != 0u) {
                if (!world_stream_detail::ReadBytes(body, pos, c.encoded_layers[l])) {
                    return ErrorCode::ERR_WAL_REPLAY_CORRUPTED;
                }
            }
        }
    }
    if (pos != body.size()) return ErrorCode::ERR_WAL_REPLAY_CORRUPTED;
    out.swap(cand);
    return ErrorCode::SUCCESS;
}

ErrorCode WorldStreamCodec::EncodePartitionCellPatchBatch(
    std::span<const WorldStreamPartitionPatch> batches, std::vector<u8>& out
) {
    std::vector<u8> buf;
    world_stream_detail::BeginFrame(buf, WorldStreamFrameType::PARTITION_CELL_PATCH);
    VarintCodec::AppendVarint32(static_cast<u32>(batches.size()), buf);
    for (const auto& b : batches) {
        VarintCodec::AppendVarint32(VarintCodec::EncodeZigZag32(b.cx), buf);
        VarintCodec::AppendVarint32(VarintCodec::EncodeZigZag32(b.cy), buf);
        VarintCodec::AppendVarint32(VarintCodec::EncodeZigZag32(b.cz), buf);
        VarintCodec::AppendVarint64(b.partition_revision, buf);
        VarintCodec::AppendVarint32(static_cast<u32>(b.edits.size()), buf);
        for (const auto& e : b.edits) {
            world_stream_detail::PutU16(buf, e.linear_index);
            world_stream_detail::PutU8(buf, e.layer);
            VarintCodec::AppendVarint32(e.value, buf);
        }
    }
    world_stream_detail::FinishFrame(buf, out);
    return ErrorCode::SUCCESS;
}

ErrorCode WorldStreamCodec::DecodePartitionCellPatchBatch(
    std::span<const u8> frame, std::vector<WorldStreamPartitionPatch>& out
) {
    WorldStreamFrameType ft{};
    std::span<const u8> body;
    const auto err = world_stream_detail::UnwrapFrame(frame, WorldStreamFrameType::PARTITION_CELL_PATCH, ft, body);
    if (err != ErrorCode::SUCCESS) return err;
    usize pos = 0;
    u32 count = 0;
    if (!world_stream_detail::ReadVarU32(body, pos, count) || count > 4096u) {
        return ErrorCode::ERR_WAL_REPLAY_CORRUPTED;
    }
    std::vector<WorldStreamPartitionPatch> cand(count);
    for (u32 i = 0; i < count; ++i) {
        auto& b = cand[i];
        u32 n_edits = 0;
        if (!world_stream_detail::ReadVarI32(body, pos, b.cx) ||
            !world_stream_detail::ReadVarI32(body, pos, b.cy) ||
            !world_stream_detail::ReadVarI32(body, pos, b.cz) ||
            !world_stream_detail::ReadVarU64(body, pos, b.partition_revision) ||
            !world_stream_detail::ReadVarU32(body, pos, n_edits) || n_edits > 65536u) {
            return ErrorCode::ERR_WAL_REPLAY_CORRUPTED;
        }
        b.edits.resize(n_edits);
        for (u32 j = 0; j < n_edits; ++j) {
            if (!world_stream_detail::ReadU16(body, pos, b.edits[j].linear_index) ||
                !world_stream_detail::ReadU8(body, pos, b.edits[j].layer) ||
                b.edits[j].layer >= 4u ||
                !world_stream_detail::ReadVarU32(body, pos, b.edits[j].value)) {
                return ErrorCode::ERR_WAL_REPLAY_CORRUPTED;
            }
        }
    }
    if (pos != body.size()) return ErrorCode::ERR_WAL_REPLAY_CORRUPTED;
    out.swap(cand);
    return ErrorCode::SUCCESS;
}

ErrorCode WorldStreamCodec::EncodePartitionUnloadBatch(
    std::span<const WorldStreamPartitionUnload> keys, std::vector<u8>& out
) {
    std::vector<u8> buf;
    world_stream_detail::BeginFrame(buf, WorldStreamFrameType::PARTITION_UNLOAD_BATCH);
    VarintCodec::AppendVarint32(static_cast<u32>(keys.size()), buf);
    for (const auto& k : keys) {
        VarintCodec::AppendVarint32(VarintCodec::EncodeZigZag32(k.cx), buf);
        VarintCodec::AppendVarint32(VarintCodec::EncodeZigZag32(k.cy), buf);
        VarintCodec::AppendVarint32(VarintCodec::EncodeZigZag32(k.cz), buf);
    }
    world_stream_detail::FinishFrame(buf, out);
    return ErrorCode::SUCCESS;
}

ErrorCode WorldStreamCodec::DecodePartitionUnloadBatch(
    std::span<const u8> frame, std::vector<WorldStreamPartitionUnload>& out
) {
    WorldStreamFrameType ft{};
    std::span<const u8> body;
    const auto err = world_stream_detail::UnwrapFrame(frame, WorldStreamFrameType::PARTITION_UNLOAD_BATCH, ft, body);
    if (err != ErrorCode::SUCCESS) return err;
    usize pos = 0;
    u32 count = 0;
    if (!world_stream_detail::ReadVarU32(body, pos, count) || count > 8192u) {
        return ErrorCode::ERR_WAL_REPLAY_CORRUPTED;
    }
    std::vector<WorldStreamPartitionUnload> cand(count);
    for (u32 i = 0; i < count; ++i) {
        if (!world_stream_detail::ReadVarI32(body, pos, cand[i].cx) ||
            !world_stream_detail::ReadVarI32(body, pos, cand[i].cy) ||
            !world_stream_detail::ReadVarI32(body, pos, cand[i].cz)) {
            return ErrorCode::ERR_WAL_REPLAY_CORRUPTED;
        }
    }
    if (pos != body.size()) return ErrorCode::ERR_WAL_REPLAY_CORRUPTED;
    out.swap(cand);
    return ErrorCode::SUCCESS;
}

ErrorCode WorldStreamCodec::EncodeEntityDeltaBatch(const WorldStreamEntityDelta& msg, std::vector<u8>& out) {
    using namespace world_stream_detail;
    std::vector<u8> wld3;
    if (!msg.mutations.empty()) {
        const auto err = SchemaDeltaCodec::Encode(msg.world_revision, msg.mutations, wld3);
        if (err != ErrorCode::SUCCESS) return err;
    }
    std::vector<u8> buf;
    buf.reserve(kFrameOverhead + 2 * kVar64Max + 5 * kVar32Max + wld3.size() +
                (msg.enter_entities.size() + msg.leave_entities.size()) * kVar64Max +
                msg.active_relations.size() * (5 * kVar64Max + sizeof(f64)));
    world_stream_detail::BeginFrame(buf, WorldStreamFrameType::ENTITY_DELTA_BATCH);
    VarintCodec::AppendVarint64(msg.world_revision, buf);
    VarintCodec::AppendVarint64(VarintCodec::EncodeZigZag64(msg.world_time), buf);
    VarintCodec::AppendVarint32(msg.acked_input_seq, buf);
    VarintCodec::AppendVarint32(static_cast<u32>(msg.enter_entities.size()), buf);
    for (const u64 id : msg.enter_entities) VarintCodec::AppendVarint64(id, buf);
    VarintCodec::AppendVarint32(static_cast<u32>(msg.leave_entities.size()), buf);
    for (const u64 id : msg.leave_entities) VarintCodec::AppendVarint64(id, buf);
    world_stream_detail::PutBytes(buf, wld3);
    VarintCodec::AppendVarint32(static_cast<u32>(msg.active_relations.size()), buf);
    for (const auto& r : msg.active_relations) {
        VarintCodec::AppendVarint64(r.relation_id, buf);
        VarintCodec::AppendVarint64(r.type_id, buf);
        VarintCodec::AppendVarint64(r.src_entity, buf);
        VarintCodec::AppendVarint64(r.dst_entity, buf);
        VarintCodec::AppendVarint64(VarintCodec::EncodeZigZag64(r.slot_or_channel), buf);
        if (!world_stream_detail::PutF64(buf, r.weight)) return ErrorCode::ERR_PATCH_NONFINITE_VALUE;
    }
    world_stream_detail::FinishFrame(buf, out);
    return ErrorCode::SUCCESS;
}

ErrorCode WorldStreamCodec::DecodeEntityDeltaBatch(std::span<const u8> frame, WorldStreamEntityDelta& out) {
    WorldStreamFrameType ft{};
    std::span<const u8> body;
    const auto err = world_stream_detail::UnwrapFrame(frame, WorldStreamFrameType::ENTITY_DELTA_BATCH, ft, body);
    if (err != ErrorCode::SUCCESS) return err;
    usize pos = 0;
    WorldStreamEntityDelta cand;
    u32 n_enter = 0, n_leave = 0, n_rel = 0;
    if (!world_stream_detail::ReadVarU64(body, pos, cand.world_revision) ||
        !world_stream_detail::ReadVarI64(body, pos, cand.world_time) ||
        !world_stream_detail::ReadVarU32(body, pos, cand.acked_input_seq) ||
        !world_stream_detail::ReadVarU32(body, pos, n_enter) || n_enter > 65536u) {
        return ErrorCode::ERR_WAL_REPLAY_CORRUPTED;
    }
    cand.enter_entities.resize(n_enter);
    for (u32 i = 0; i < n_enter; ++i) {
        if (!world_stream_detail::ReadVarU64(body, pos, cand.enter_entities[i])) return ErrorCode::ERR_WAL_REPLAY_CORRUPTED;
    }
    if (!world_stream_detail::ReadVarU32(body, pos, n_leave) || n_leave > 65536u) {
        return ErrorCode::ERR_WAL_REPLAY_CORRUPTED;
    }
    cand.leave_entities.resize(n_leave);
    for (u32 i = 0; i < n_leave; ++i) {
        if (!world_stream_detail::ReadVarU64(body, pos, cand.leave_entities[i])) return ErrorCode::ERR_WAL_REPLAY_CORRUPTED;
    }
    std::vector<u8> wld3;
    if (!world_stream_detail::ReadBytes(body, pos, wld3)) return ErrorCode::ERR_WAL_REPLAY_CORRUPTED;
    if (!wld3.empty()) {
        SchemaDeltaPacket pkt;
        const auto derr = SchemaDeltaCodec::Decode(wld3, pkt);
        if (derr != ErrorCode::SUCCESS) return derr;
        cand.mutations = std::move(pkt.mutations);
    }
    if (!world_stream_detail::ReadVarU32(body, pos, n_rel) || n_rel > 65536u) {
        return ErrorCode::ERR_WAL_REPLAY_CORRUPTED;
    }
    cand.active_relations.resize(n_rel);
    for (u32 i = 0; i < n_rel; ++i) {
        auto& r = cand.active_relations[i];
        if (!world_stream_detail::ReadVarU64(body, pos, r.relation_id) ||
            !world_stream_detail::ReadVarU64(body, pos, r.type_id) ||
            !world_stream_detail::ReadVarU64(body, pos, r.src_entity) ||
            !world_stream_detail::ReadVarU64(body, pos, r.dst_entity) ||
            !world_stream_detail::ReadVarI64(body, pos, r.slot_or_channel) ||
            !world_stream_detail::ReadF64(body, pos, r.weight)) {
            return ErrorCode::ERR_WAL_REPLAY_CORRUPTED;
        }
    }
    if (pos != body.size()) return ErrorCode::ERR_WAL_REPLAY_CORRUPTED;
    out = std::move(cand);
    return ErrorCode::SUCCESS;
}

ErrorCode WorldStreamCodec::EncodeWorldEventBatch(std::span<const WorldStreamEvent> events, std::vector<u8>& out) {
    std::vector<u8> buf;
    world_stream_detail::BeginFrame(buf, WorldStreamFrameType::WORLD_EVENT_BATCH);
    VarintCodec::AppendVarint32(static_cast<u32>(events.size()), buf);
    for (const auto& c : events) {
        world_stream_detail::PutU16(buf, c.event_kind);
        if (!world_stream_detail::PutF32(buf, c.x) || !world_stream_detail::PutF32(buf, c.y) || !world_stream_detail::PutF32(buf, c.z)) {
            return ErrorCode::ERR_PATCH_NONFINITE_VALUE;
        }
        VarintCodec::AppendVarint64(c.source_entity, buf);
        VarintCodec::AppendVarint32(c.param_a, buf);
        VarintCodec::AppendVarint32(VarintCodec::EncodeZigZag32(c.param_b), buf);
    }
    world_stream_detail::FinishFrame(buf, out);
    return ErrorCode::SUCCESS;
}

ErrorCode WorldStreamCodec::DecodeWorldEventBatch(std::span<const u8> frame, std::vector<WorldStreamEvent>& out) {
    WorldStreamFrameType ft{};
    std::span<const u8> body;
    const auto err = world_stream_detail::UnwrapFrame(frame, WorldStreamFrameType::WORLD_EVENT_BATCH, ft, body);
    if (err != ErrorCode::SUCCESS) return err;
    usize pos = 0;
    u32 count = 0;
    if (!world_stream_detail::ReadVarU32(body, pos, count) || count > 4096u) {
        return ErrorCode::ERR_WAL_REPLAY_CORRUPTED;
    }
    std::vector<WorldStreamEvent> cand(count);
    for (u32 i = 0; i < count; ++i) {
        auto& c = cand[i];
        if (!world_stream_detail::ReadU16(body, pos, c.event_kind) ||
            !world_stream_detail::ReadF32(body, pos, c.x) ||
            !world_stream_detail::ReadF32(body, pos, c.y) ||
            !world_stream_detail::ReadF32(body, pos, c.z) ||
            !world_stream_detail::ReadVarU64(body, pos, c.source_entity) ||
            !world_stream_detail::ReadVarU32(body, pos, c.param_a) ||
            !world_stream_detail::ReadVarI32(body, pos, c.param_b)) {
            return ErrorCode::ERR_WAL_REPLAY_CORRUPTED;
        }
    }
    if (pos != body.size()) return ErrorCode::ERR_WAL_REPLAY_CORRUPTED;
    out.swap(cand);
    return ErrorCode::SUCCESS;
}

ErrorCode WorldStreamCodec::EncodeClientHelloSubscribe(const WorldStreamClientHello& msg, std::vector<u8>& out) {
    std::vector<u8> buf;
    world_stream_detail::BeginFrame(buf, WorldStreamFrameType::CLIENT_HELLO_SUBSCRIBE);
    world_stream_detail::PutStr(buf, msg.participant_name);
    world_stream_detail::PutU16(buf, msg.view_radius_xz);
    world_stream_detail::PutU16(buf, msg.view_radius_y);
    world_stream_detail::PutU32(buf, msg.capability_flags);
    world_stream_detail::PutStr(buf, msg.requested_world_id);
    world_stream_detail::PutStr(buf, msg.requested_branch_id);
    world_stream_detail::FinishFrame(buf, out);
    return ErrorCode::SUCCESS;
}

ErrorCode WorldStreamCodec::DecodeClientHelloSubscribe(std::span<const u8> frame, WorldStreamClientHello& out) {
    WorldStreamFrameType ft{};
    std::span<const u8> body;
    const auto err = world_stream_detail::UnwrapFrame(frame, WorldStreamFrameType::CLIENT_HELLO_SUBSCRIBE, ft, body);
    if (err != ErrorCode::SUCCESS) return err;
    usize pos = 0;
    WorldStreamClientHello cand;
    if (!world_stream_detail::ReadStr(body, pos, cand.participant_name) ||
        !world_stream_detail::ReadU16(body, pos, cand.view_radius_xz) ||
        !world_stream_detail::ReadU16(body, pos, cand.view_radius_y) ||
        !world_stream_detail::ReadU32(body, pos, cand.capability_flags) ||
        !world_stream_detail::ReadStr(body, pos, cand.requested_world_id) ||
        !world_stream_detail::ReadStr(body, pos, cand.requested_branch_id) ||
        pos != body.size()) {
        return ErrorCode::ERR_WAL_REPLAY_CORRUPTED;
    }
    out = std::move(cand);
    return ErrorCode::SUCCESS;
}

ErrorCode WorldStreamCodec::EncodeClientInputCmd(const WorldStreamClientInput& msg, std::vector<u8>& out) {
    std::vector<u8> buf;
    world_stream_detail::BeginFrame(buf, WorldStreamFrameType::CLIENT_INPUT_CMD);
    VarintCodec::AppendVarint32(msg.input_seq, buf);
    VarintCodec::AppendVarint32(msg.client_tick, buf);
    if (!world_stream_detail::PutF32(buf, msg.move_x) || !world_stream_detail::PutF32(buf, msg.move_y) ||
        !world_stream_detail::PutF32(buf, msg.move_z) || !world_stream_detail::PutF32(buf, msg.yaw) ||
        !world_stream_detail::PutF32(buf, msg.pitch)) {
        return ErrorCode::ERR_PATCH_NONFINITE_VALUE;
    }
    world_stream_detail::PutU32(buf, msg.buttons_mask);
    world_stream_detail::PutU16(buf, msg.selected_slot);
    world_stream_detail::FinishFrame(buf, out);
    return ErrorCode::SUCCESS;
}

ErrorCode WorldStreamCodec::DecodeClientInputCmd(std::span<const u8> frame, WorldStreamClientInput& out) noexcept {
    WorldStreamFrameType ft{};
    std::span<const u8> body;
    const auto err = world_stream_detail::UnwrapFrame(frame, WorldStreamFrameType::CLIENT_INPUT_CMD, ft, body);
    if (err != ErrorCode::SUCCESS) return err;
    usize pos = 0;
    WorldStreamClientInput cand;
    if (!world_stream_detail::ReadVarU32(body, pos, cand.input_seq) ||
        !world_stream_detail::ReadVarU32(body, pos, cand.client_tick) ||
        !world_stream_detail::ReadF32(body, pos, cand.move_x) ||
        !world_stream_detail::ReadF32(body, pos, cand.move_y) ||
        !world_stream_detail::ReadF32(body, pos, cand.move_z) ||
        !world_stream_detail::ReadF32(body, pos, cand.yaw) ||
        !world_stream_detail::ReadF32(body, pos, cand.pitch) ||
        !world_stream_detail::ReadU32(body, pos, cand.buttons_mask) ||
        !world_stream_detail::ReadU16(body, pos, cand.selected_slot) ||
        pos != body.size()) {
        return ErrorCode::ERR_WAL_REPLAY_CORRUPTED;
    }
    out = cand;
    return ErrorCode::SUCCESS;
}

ErrorCode WorldStreamCodec::EncodeClientSpatialAction(const WorldStreamSpatialAction& msg, std::vector<u8>& out) {
    std::vector<u8> buf;
    world_stream_detail::BeginFrame(buf, WorldStreamFrameType::CLIENT_SPATIAL_ACTION);
    world_stream_detail::PutU8(buf, msg.action_kind);
    VarintCodec::AppendVarint32(VarintCodec::EncodeZigZag32(msg.cell_x), buf);
    VarintCodec::AppendVarint32(VarintCodec::EncodeZigZag32(msg.cell_y), buf);
    VarintCodec::AppendVarint32(VarintCodec::EncodeZigZag32(msg.cell_z), buf);
    world_stream_detail::PutU8(buf, static_cast<u8>(msg.face));
    world_stream_detail::PutU8(buf, msg.layer);
    VarintCodec::AppendVarint32(msg.material_or_item_id, buf);
    world_stream_detail::FinishFrame(buf, out);
    return ErrorCode::SUCCESS;
}

ErrorCode WorldStreamCodec::DecodeClientSpatialAction(std::span<const u8> frame, WorldStreamSpatialAction& out) noexcept {
    WorldStreamFrameType ft{};
    std::span<const u8> body;
    const auto err = world_stream_detail::UnwrapFrame(frame, WorldStreamFrameType::CLIENT_SPATIAL_ACTION, ft, body);
    if (err != ErrorCode::SUCCESS) return err;
    usize pos = 0;
    WorldStreamSpatialAction cand;
    u8 raw_face = 0;
    if (!world_stream_detail::ReadU8(body, pos, cand.action_kind) ||
        !world_stream_detail::ReadVarI32(body, pos, cand.cell_x) ||
        !world_stream_detail::ReadVarI32(body, pos, cand.cell_y) ||
        !world_stream_detail::ReadVarI32(body, pos, cand.cell_z) ||
        !world_stream_detail::ReadU8(body, pos, raw_face) ||
        !world_stream_detail::ReadU8(body, pos, cand.layer) ||
        !world_stream_detail::ReadVarU32(body, pos, cand.material_or_item_id) ||
        pos != body.size()) {
        return ErrorCode::ERR_WAL_REPLAY_CORRUPTED;
    }
    cand.face = static_cast<i8>(raw_face);
    out = cand;
    return ErrorCode::SUCCESS;
}

ErrorCode WorldStreamCodec::EncodeClientContainerAction(const WorldStreamContainerAction& msg, std::vector<u8>& out) {
    std::vector<u8> buf;
    world_stream_detail::BeginFrame(buf, WorldStreamFrameType::CLIENT_CONTAINER_ACTION);
    world_stream_detail::PutU8(buf, msg.action_kind);
    VarintCodec::AppendVarint64(msg.container_entity_id, buf);
    VarintCodec::AppendVarint32(VarintCodec::EncodeZigZag32(msg.src_slot), buf);
    VarintCodec::AppendVarint32(VarintCodec::EncodeZigZag32(msg.dst_slot), buf);
    VarintCodec::AppendVarint32(msg.count_or_recipe_id, buf);
    world_stream_detail::FinishFrame(buf, out);
    return ErrorCode::SUCCESS;
}

ErrorCode WorldStreamCodec::DecodeClientContainerAction(std::span<const u8> frame, WorldStreamContainerAction& out) noexcept {
    WorldStreamFrameType ft{};
    std::span<const u8> body;
    const auto err = world_stream_detail::UnwrapFrame(frame, WorldStreamFrameType::CLIENT_CONTAINER_ACTION, ft, body);
    if (err != ErrorCode::SUCCESS) return err;
    usize pos = 0;
    WorldStreamContainerAction cand;
    if (!world_stream_detail::ReadU8(body, pos, cand.action_kind) ||
        !world_stream_detail::ReadVarU64(body, pos, cand.container_entity_id) ||
        !world_stream_detail::ReadVarI32(body, pos, cand.src_slot) ||
        !world_stream_detail::ReadVarI32(body, pos, cand.dst_slot) ||
        !world_stream_detail::ReadVarU32(body, pos, cand.count_or_recipe_id) ||
        pos != body.size()) {
        return ErrorCode::ERR_WAL_REPLAY_CORRUPTED;
    }
    out = cand;
    return ErrorCode::SUCCESS;
}

ErrorCode WorldStreamCodec::EncodeServerPoseSnapshot(const WorldStreamPoseSnapshot& msg, std::vector<u8>& out) {
    using namespace world_stream_detail;
    std::vector<u8> buf;
    buf.reserve(kFrameOverhead + 2 * kVar64Max + kVar32Max +
                msg.poses.size() * (kVar64Max + 2 * kVar32Max + 8 * sizeof(f32)));
    world_stream_detail::BeginFrame(buf, WorldStreamFrameType::SERVER_POSE_SNAPSHOT);
    VarintCodec::AppendVarint64(msg.server_tick, buf);
    VarintCodec::AppendVarint64(msg.world_revision, buf);
    VarintCodec::AppendVarint32(static_cast<u32>(msg.poses.size()), buf);
    for (const auto& p : msg.poses) {
        VarintCodec::AppendVarint64(p.entity_id, buf);
        VarintCodec::AppendVarint32(p.acked_input_seq, buf);
        if (!world_stream_detail::PutF32(buf, p.x) ||
            !world_stream_detail::PutF32(buf, p.y) ||
            !world_stream_detail::PutF32(buf, p.z) ||
            !world_stream_detail::PutF32(buf, p.vx) ||
            !world_stream_detail::PutF32(buf, p.vy) ||
            !world_stream_detail::PutF32(buf, p.vz) ||
            !world_stream_detail::PutF32(buf, p.yaw) ||
            !world_stream_detail::PutF32(buf, p.pitch)) {
            return ErrorCode::ERR_WAL_REPLAY_CORRUPTED;
        }
        VarintCodec::AppendVarint32(p.state_flags, buf);
    }
    world_stream_detail::FinishFrame(buf, out);
    return ErrorCode::SUCCESS;
}

ErrorCode WorldStreamCodec::DecodeServerPoseSnapshot(std::span<const u8> frame, WorldStreamPoseSnapshot& out) {
    WorldStreamFrameType ft{};
    std::span<const u8> body;
    const auto err = world_stream_detail::UnwrapFrame(frame, WorldStreamFrameType::SERVER_POSE_SNAPSHOT, ft, body);
    if (err != ErrorCode::SUCCESS) return err;
    usize pos = 0;
    WorldStreamPoseSnapshot cand;
    u32 count = 0;
    if (!world_stream_detail::ReadVarU64(body, pos, cand.server_tick) ||
        !world_stream_detail::ReadVarU64(body, pos, cand.world_revision) ||
        !world_stream_detail::ReadVarU32(body, pos, count) || count > 4096u) {
        return ErrorCode::ERR_WAL_REPLAY_CORRUPTED;
    }
    cand.poses.resize(count);
    for (u32 i = 0; i < count; ++i) {
        auto& p = cand.poses[i];
        if (!world_stream_detail::ReadVarU64(body, pos, p.entity_id) ||
            !world_stream_detail::ReadVarU32(body, pos, p.acked_input_seq) ||
            !world_stream_detail::ReadF32(body, pos, p.x) ||
            !world_stream_detail::ReadF32(body, pos, p.y) ||
            !world_stream_detail::ReadF32(body, pos, p.z) ||
            !world_stream_detail::ReadF32(body, pos, p.vx) ||
            !world_stream_detail::ReadF32(body, pos, p.vy) ||
            !world_stream_detail::ReadF32(body, pos, p.vz) ||
            !world_stream_detail::ReadF32(body, pos, p.yaw) ||
            !world_stream_detail::ReadF32(body, pos, p.pitch) ||
            !world_stream_detail::ReadVarU32(body, pos, p.state_flags)) {
            return ErrorCode::ERR_WAL_REPLAY_CORRUPTED;
        }
    }
    if (pos != body.size()) return ErrorCode::ERR_WAL_REPLAY_CORRUPTED;
    out = std::move(cand);
    return ErrorCode::SUCCESS;
}

ErrorCode WorldStreamCodec::EncodeClientDeliveryAck(const WorldStreamDeliveryAck& msg, std::vector<u8>& out) {
    if (msg.ack_stage > 2u) return ErrorCode::ERR_WAL_REPLAY_CORRUPTED;
    std::vector<u8> buf;
    world_stream_detail::BeginFrame(buf, WorldStreamFrameType::CLIENT_DELIVERY_ACK);
    world_stream_detail::PutU8(buf, msg.ack_stage);
    world_stream_detail::PutU8(buf, msg.media_channel);
    VarintCodec::AppendVarint64(msg.ack_position, buf);
    VarintCodec::AppendVarint64(msg.network_seq, buf);
    VarintCodec::AppendVarint64(msg.state_revision, buf);
    world_stream_detail::PutStr(buf, msg.subscription_id);
    world_stream_detail::PutStr(buf, msg.delivery_id);
    world_stream_detail::FinishFrame(buf, out);
    return ErrorCode::SUCCESS;
}

ErrorCode WorldStreamCodec::DecodeClientDeliveryAck(std::span<const u8> frame, WorldStreamDeliveryAck& out) {
    WorldStreamFrameType ft{};
    std::span<const u8> body;
    const auto err = world_stream_detail::UnwrapFrame(frame, WorldStreamFrameType::CLIENT_DELIVERY_ACK, ft, body);
    if (err != ErrorCode::SUCCESS) return err;
    usize pos = 0;
    WorldStreamDeliveryAck cand;
    if (!world_stream_detail::ReadU8(body, pos, cand.ack_stage) || cand.ack_stage > 2u ||
        !world_stream_detail::ReadU8(body, pos, cand.media_channel) ||
        !world_stream_detail::ReadVarU64(body, pos, cand.ack_position) ||
        !world_stream_detail::ReadVarU64(body, pos, cand.network_seq) ||
        !world_stream_detail::ReadVarU64(body, pos, cand.state_revision) ||
        !world_stream_detail::ReadStr(body, pos, cand.subscription_id) ||
        !world_stream_detail::ReadStr(body, pos, cand.delivery_id) ||
        pos != body.size()) {
        return ErrorCode::ERR_WAL_REPLAY_CORRUPTED;
    }
    out = std::move(cand);
    return ErrorCode::SUCCESS;
}

void WorldAoiStreamEngine::RegisterClient(
    u64 conn_id,
    u64 participant_entity,
    f32 pos_x,
    f32 pos_y,
    f32 pos_z,
    i32 rxz,
    i32 ry,
    u64 open_container_entity
) {
    ClientStreamState st;
    st.conn_id = conn_id;
    st.participant_entity = participant_entity;
    st.open_container_entity = open_container_entity;
    st.obs_x = pos_x;
    st.obs_y = pos_y;
    st.obs_z = pos_z;
    st.rxz = (std::max)(0, rxz);
    st.ry = (std::max)(0, ry);
    clients_[conn_id] = std::move(st);
}

void WorldAoiStreamEngine::UpdateClientObserver(
    u64 conn_id,
    f32 pos_x,
    f32 pos_y,
    f32 pos_z,
    std::optional<i32> rxz,
    std::optional<i32> ry,
    std::optional<u64> open_container_entity
) {
    auto it = clients_.find(conn_id);
    if (it == clients_.end()) return;
    it->second.obs_x = pos_x;
    it->second.obs_y = pos_y;
    it->second.obs_z = pos_z;
    if ((rxz && it->second.rxz != (std::max)(0, *rxz)) || (ry && it->second.ry != (std::max)(0, *ry)))
        it->second.complete_partition_version = 0;
    if (rxz) it->second.rxz = (std::max)(0, *rxz);
    if (ry) it->second.ry = (std::max)(0, *ry);
    if (open_container_entity) it->second.open_container_entity = *open_container_entity;
}

void WorldAoiStreamEngine::SetClientAckedInputSeq(u64 conn_id, u32 seq) {
    if (auto it = clients_.find(conn_id); it != clients_.end()) {
        it->second.acked_input_seq = (std::max)(it->second.acked_input_seq, seq);
    }
}

void WorldAoiStreamEngine::RemoveClient(u64 conn_id) {
    clients_.erase(conn_id);
}

const WorldAoiStreamEngine::ClientStreamState* WorldAoiStreamEngine::FindClient(u64 conn_id) const noexcept {
    const auto it = clients_.find(conn_id);
    return it == clients_.end() ? nullptr : &it->second;
}

void WorldAoiStreamEngine::FinalizeEntityAndRelationFrames(
    ClientStreamState& cli,
    const kernel::WorldSnapshot& snap,
    const kernel::RelationCsrGraph& csr_graph,
    const WorldAoiSchemaConfig& cfg,
    std::unordered_set<u64> visible_set,
    std::vector<std::vector<u8>>& out_frames,
    const WorldStreamViewFilter* view
) {
    auto is_entity_alive_non_partition = [&](kernel::PersistentIdentity id, bool include_dead = false) -> bool {
        if (view && !view->EntityVisible(id.value)) return false;
        const auto it = snap.entities.find(id);
        if (it == snap.entities.end()) return false;
        const auto& ent = it->second;
        if (const auto kt = ent.fields.find(cfg.field_entity_kind); kt != ent.fields.end()) {
            if (const auto* sv = std::get_if<i64>(&kt->second.StorageValue());
                sv && *sv == static_cast<i64>(cfg.kind_partition_override)) {
                return false;
            }
            if (const auto* ts = std::get_if<std::string>(&kt->second.StorageValue()); ts && !cfg.partition_class.empty() && *ts==cfg.partition_class) {
                return false;
            }
        }
        if (const auto at = ent.fields.find(cfg.field_alive); at != ent.fields.end()) {
            if (const auto* bv = std::get_if<bool>(&at->second.StorageValue()); bv && !*bv && !include_dead) {
                return false;
            }
        }
        return true;
    };

    if (cli.participant_entity && is_entity_alive_non_partition({cli.participant_entity}, true))
        visible_set.insert(cli.participant_entity);
    if (cli.open_container_entity && is_entity_alive_non_partition({cli.open_container_entity}))
        visible_set.insert(cli.open_container_entity);

    // Only the initial rows can grant a one-hop expansion. Keep the expanded
    // list for the ordered delta instead of walking the hash table again.
    std::vector<u64> sorted_vis(visible_set.begin(), visible_set.end());
    const auto base_count = sorted_vis.size();
    for (std::size_t i = 0; i < base_count; ++i) {
        const u64 eid = sorted_vis[i];
        for (const auto& edge : csr_graph.GetIncidentEdges(kernel::PersistentIdentity{eid})) {
            if ((edge.type.type_id == cfg.rel_type_contains || edge.type.type_id == cfg.rel_type_equipped) &&
                edge.self_role_id == 1u && edge.peer.IsValid() && is_entity_alive_non_partition(edge.peer) &&
                visible_set.insert(edge.peer.value).second)
                sorted_vis.push_back(edge.peer.value);
        }
    }

    WorldStreamEntityDelta delta;
    delta.world_revision = snap.revision;
    delta.world_time = snap.time;
    delta.acked_input_seq = cli.acked_input_seq;

    for (auto it = cli.known_entities.begin(); it != cli.known_entities.end(); ) {
        if (!visible_set.contains(it->first)) {
            delta.leave_entities.push_back(it->first);
            cli.known_field_versions.erase(it->first);
            it = cli.known_entities.erase(it);
        } else {
            ++it;
        }
    }

    std::sort(sorted_vis.begin(), sorted_vis.end());
    for (const u64 eid : sorted_vis) {
        const auto sit = snap.entities.find(kernel::PersistentIdentity{eid});
        if (sit == snap.entities.end()) continue;
        const auto& fields = sit->second.fields;
        auto [kit, entering] = cli.known_entities.try_emplace(eid);
        auto& known = kit->second;
        const auto version = view ? view->VisibleFieldsVersion(eid) : 0;
        if (version) {
            auto [it, inserted] = cli.known_field_versions.try_emplace(eid, version);
            if (!entering && !inserted && it->second == version) continue;
            it->second = version;
        } else {
            cli.known_field_versions.erase(eid);
        }
        if (!entering) {
            const auto mutation_start = delta.mutations.size();
            auto previous = known.begin();
            for (const auto& [fid, val] : fields) {
                if (previous != known.end() && previous->first < fid) break;
                const bool already_known = previous != known.end() && previous->first == fid;
                if (view && !view->FieldVisible(eid, fid)) {
                    if (already_known) break;
                    continue;
                }
                if (already_known) {
                    if (previous->second.IsPresent() && !val.IsPresent()) break;
                    auto& old = (previous++)->second;
                    if (old == val) continue;
                    old = val;
                } else {
                    known.emplace_hint(previous, fid, val);
                }
                if (val.IsPresent()) delta.mutations.push_back({kernel::PersistentIdentity{eid}, fid, kernel::MutationOp::SET, val});
            }
            if (previous == known.end()) continue;
            // A previously sent field disappeared or became private. Replace the row on the client.
            delta.mutations.resize(mutation_start);
            delta.leave_entities.push_back(eid);
            known.clear();
        }
        delta.enter_entities.push_back(eid);
        for (const auto& [fid, val] : fields) {
            if (view && !view->FieldVisible(eid, fid)) continue;
            known.emplace_hint(known.end(), fid, val);
            if (val.IsPresent()) delta.mutations.push_back({kernel::PersistentIdentity{eid}, fid, kernel::MutationOp::SET, val});
        }
    }

    if (snap.relations.IsPresent() && snap.relations.Get() != nullptr) {
        const auto& rel_state = *snap.relations.Get();
        for (const auto& [rid, fact] : rel_state.facts) {
            if ((view && !view->RelationVisible(rid.value)) || fact.IsCancelled() || fact.closed.has_value()) continue;
            if (fact.spec.endpoints.size() < 2u) continue;
            const u64 src = fact.spec.endpoints[0].entity.value;
            const u64 dst = fact.spec.endpoints[1].entity.value;
            if (!visible_set.contains(src) || !visible_set.contains(dst)) continue;
            i64 slot_val = 0;
            if (const auto ait = fact.spec.attributes.find(cfg.attr_slot_index);
                ait != fact.spec.attributes.end()) {
                if (const auto* iv = std::get_if<i64>(&ait->second.StorageValue())) slot_val = *iv;
            }
            f64 weight_val = 0.0;
            for (const auto& [_, aval] : fact.spec.attributes) {
                if (const auto* rv = std::get_if<f64>(&aval.StorageValue())) {
                    weight_val = std::isfinite(*rv) ? *rv : 0.0;
                    break;
                }
            }
            delta.active_relations.push_back(WorldStreamRelationSummary{
                rid.value, fact.spec.type.type_id, src, dst, slot_val, weight_val});
        }
    }

    const bool rels_changed = (delta.active_relations != cli.known_relations);
    const bool seq_changed = (cli.acked_input_seq != cli.last_sent_acked_seq);
    if (!cli.sent_initial_entity_frame || !delta.enter_entities.empty() || !delta.leave_entities.empty() ||
        !delta.mutations.empty() || rels_changed || seq_changed) {
        std::vector<u8> bytes;
        if (WorldStreamCodec::EncodeEntityDeltaBatch(delta, bytes) == ErrorCode::SUCCESS) {
            out_frames.push_back(std::move(bytes));
            cli.sent_initial_entity_frame = true;
            cli.known_relations = std::move(delta.active_relations);
            cli.last_sent_acked_seq = cli.acked_input_seq;
        }
    }
}

} // namespace worldloom::external
