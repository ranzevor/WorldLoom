#pragma once

#include <worldloom/core/types.hpp>
#include <worldloom/core/error_codes.hpp>
#include <worldloom/core/math.hpp>
#include <worldloom/kernel/world_values.hpp>
#include <worldloom/kernel/world_runtime.hpp>
#include <worldloom/protocol/crc32.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <span>
#include <vector>

namespace worldloom::external {

using namespace worldloom::core;

enum class CommandType : u16 {
    CMD_UNKNOWN         = 0x0000,
    CMD_MOVE_INTENT     = 0x0001,
    CMD_SUBMIT_TX       = 0x0002,
    CMD_SPAWN_ENTITY    = 0x0003,
    CMD_INTERACT_ENTITY = 0x0004,
    CMD_MCP_INVOKE      = 0x0005
};

enum class CommandValidationStatus : u8 {
    VALID                         = 0,
    ERR_LENGTH_INSUFFICIENT       = 1,
    ERR_MAGIC_OR_VERSION          = 2,
    ERR_PAYLOAD_LIMIT_EXCEEDED    = 3,
    ERR_REPLAY_DUPLICATE          = 4,
    ERR_FLOATING_NAN_INF          = 5,
    ERR_SPEED_CHEAT               = 6,
    ERR_COORDINATES_OUT_OF_BOUNDS = 7,
    ERR_CHECKSUM_MISMATCH         = 8,
    ERR_UNKNOWN_COMMAND           = 9
};

#pragma pack(push, 1)
struct CommandPduHeaderPOD {
    u32 magic;
    u16 version;
    u16 cmd_type;
    u32 seq_id;
    u64 sender_guid;
    u16 payload_len;
    u16 checksum_crc16;

    [[nodiscard]] constexpr CommandType GetCommandType() const noexcept {
        return static_cast<CommandType>(cmd_type);
    }
};

static_assert(sizeof(CommandPduHeaderPOD) == 24, "CommandPduHeaderPOD must be exactly 24 bytes");
static_assert(TriviallyCopyablePOD<CommandPduHeaderPOD>, "CommandPduHeaderPOD must be standard layout POD");

struct alignas(64) ParsedCommandContextPOD {
    CommandPduHeaderPOD header;
    u32 session_idx;
    u32 target_handle_idx;
    u32 target_handle_gen;
    u8  validation_status;
    u8  reserved_flags;
    u16 reserved_padding;
    u8  inline_payload[24];

    [[nodiscard]] constexpr CommandValidationStatus GetStatus() const noexcept {
        return static_cast<CommandValidationStatus>(validation_status);
    }
    [[nodiscard]] constexpr bool IsValid() const noexcept {
        return validation_status == static_cast<u8>(CommandValidationStatus::VALID);
    }
};

static_assert(sizeof(ParsedCommandContextPOD) == 64, "ParsedCommandContextPOD must be exactly 64 bytes");
static_assert(alignof(ParsedCommandContextPOD) == 64, "ParsedCommandContextPOD must have 64-byte alignment");
static_assert(TriviallyCopyablePOD<ParsedCommandContextPOD>, "ParsedCommandContextPOD must be standard layout POD");
#pragma pack(pop)

struct ParsedMoveIntent {
    f32 dx{0.0f};
    f32 dy{0.0f};
    f32 target_angle_rad{0.0f};
    u32 action_flags{0};
};

struct ParsedInteraction {
    u32 target_handle_idx{0};
    u32 target_handle_gen{0};
    u32 action_id{0};
    u32 parameter{0};
};

struct CommandValidationPolicy {
    bool enforce_world_bounds{false};
    f32 min_coord{-1e6f};
    f32 max_coord{1e6f};
    f32 max_speed_limit{12.0f};
    u16 max_payload_len{4096};
    usize dedup_window_size{1024};
};

/**
 * @brief Configurable Spec-26 binary command deserializer & validator with WorldActionRequest bridge.
 */
class CommandDeserializerValidator {
public:
    static constexpr u32 kMagicWord = 0x574C4D31u; // "WLM1"
    static constexpr u16 kProtocolVersion = 1;

    explicit CommandDeserializerValidator(CommandValidationPolicy policy = {})
        : policy_(policy),
          deduplication_window_(std::max<usize>(16, policy.dedup_window_size)) {}

    [[nodiscard]] const CommandValidationPolicy& Policy() const noexcept { return policy_; }
    void SetPolicy(const CommandValidationPolicy& policy) {
        policy_ = policy;
        deduplication_window_.assign(std::max<usize>(16, policy.dedup_window_size), DedupEntry{});
        dedup_cursor_ = 0;
    }

    void ResetDeduplicationWindow() noexcept {
        std::fill(deduplication_window_.begin(), deduplication_window_.end(), DedupEntry{});
        dedup_cursor_ = 0;
    }

    [[nodiscard]] static u16 ComputeCRC16(std::span<const u8> data) noexcept {
        u16 crc = 0xFFFF;
        for (const u8 byte : data) {
            crc ^= static_cast<u16>(byte) << 8;
            for (int i = 0; i < 8; ++i) {
                crc = (crc & 0x8000u) ? static_cast<u16>((crc << 1) ^ 0x1021u)
                                      : static_cast<u16>(crc << 1);
            }
        }
        return crc;
    }

    [[nodiscard]] bool DeserializeAndValidate(
        std::span<const u8> raw_bytes,
        u32 session_idx,
        ParsedCommandContextPOD& out_ctx
    ) noexcept {
        std::memset(&out_ctx, 0, sizeof(out_ctx));
        out_ctx.session_idx = session_idx;

        if (raw_bytes.size() < sizeof(CommandPduHeaderPOD)) {
            out_ctx.validation_status = static_cast<u8>(CommandValidationStatus::ERR_LENGTH_INSUFFICIENT);
            return false;
        }
        std::memcpy(&out_ctx.header, raw_bytes.data(), sizeof(CommandPduHeaderPOD));

        if (out_ctx.header.magic != kMagicWord || out_ctx.header.version != kProtocolVersion) {
            out_ctx.validation_status = static_cast<u8>(CommandValidationStatus::ERR_MAGIC_OR_VERSION);
            return false;
        }
        if (out_ctx.header.payload_len > policy_.max_payload_len ||
            raw_bytes.size() < sizeof(CommandPduHeaderPOD) + out_ctx.header.payload_len) {
            out_ctx.validation_status = static_cast<u8>(CommandValidationStatus::ERR_PAYLOAD_LIMIT_EXCEEDED);
            return false;
        }

        const auto payload = raw_bytes.subspan(sizeof(CommandPduHeaderPOD), out_ctx.header.payload_len);
        if (ComputeCRC16(payload) != out_ctx.header.checksum_crc16) {
            out_ctx.validation_status = static_cast<u8>(CommandValidationStatus::ERR_CHECKSUM_MISMATCH);
            return false;
        }

        const auto cmd_type = out_ctx.header.GetCommandType();
        if (cmd_type == CommandType::CMD_UNKNOWN ||
            static_cast<u16>(cmd_type) > static_cast<u16>(CommandType::CMD_MCP_INVOKE)) {
            out_ctx.validation_status = static_cast<u8>(CommandValidationStatus::ERR_UNKNOWN_COMMAND);
            return false;
        }

        if (IsDuplicate(session_idx, out_ctx.header.sender_guid, out_ctx.header.seq_id)) {
            out_ctx.validation_status = static_cast<u8>(CommandValidationStatus::ERR_REPLAY_DUPLICATE);
            return false;
        }

        const usize copy_len = std::min<usize>(payload.size(), sizeof(out_ctx.inline_payload));
        if (copy_len > 0) std::memcpy(out_ctx.inline_payload, payload.data(), copy_len);

        if (cmd_type == CommandType::CMD_MOVE_INTENT) {
            if (payload.size() < sizeof(ParsedMoveIntent)) {
                out_ctx.validation_status = static_cast<u8>(CommandValidationStatus::ERR_LENGTH_INSUFFICIENT);
                return false;
            }
            ParsedMoveIntent move{};
            std::memcpy(&move, payload.data(), sizeof(move));
            if (!std::isfinite(move.dx) || !std::isfinite(move.dy) ||
                !std::isfinite(move.target_angle_rad)) {
                out_ctx.validation_status = static_cast<u8>(CommandValidationStatus::ERR_FLOATING_NAN_INF);
                return false;
            }
            if (policy_.enforce_world_bounds &&
                (move.dx < policy_.min_coord || move.dx > policy_.max_coord ||
                 move.dy < policy_.min_coord || move.dy > policy_.max_coord)) {
                out_ctx.validation_status = static_cast<u8>(CommandValidationStatus::ERR_COORDINATES_OUT_OF_BOUNDS);
                return false;
            }
            const f32 speed_sq = move.dx * move.dx + move.dy * move.dy;
            if (speed_sq > policy_.max_speed_limit * policy_.max_speed_limit + 1e-4f) {
                out_ctx.validation_status = static_cast<u8>(CommandValidationStatus::ERR_SPEED_CHEAT);
                return false;
            }
        } else if (cmd_type == CommandType::CMD_INTERACT_ENTITY) {
            if (payload.size() < sizeof(ParsedInteraction)) {
                out_ctx.validation_status = static_cast<u8>(CommandValidationStatus::ERR_LENGTH_INSUFFICIENT);
                return false;
            }
            ParsedInteraction inter{};
            std::memcpy(&inter, payload.data(), sizeof(inter));
            out_ctx.target_handle_idx = inter.target_handle_idx;
            out_ctx.target_handle_gen = inter.target_handle_gen;
        }

        RecordAccepted(session_idx, out_ctx.header.sender_guid, out_ctx.header.seq_id);
        out_ctx.validation_status = static_cast<u8>(CommandValidationStatus::VALID);
        return true;
    }

    [[nodiscard]] static ParsedMoveIntent DecodeMoveIntent(const ParsedCommandContextPOD& ctx) noexcept {
        ParsedMoveIntent move{};
        std::memcpy(&move, ctx.inline_payload, sizeof(move));
        return move;
    }

    [[nodiscard]] static ParsedInteraction DecodeInteraction(const ParsedCommandContextPOD& ctx) noexcept {
        ParsedInteraction inter{};
        std::memcpy(&inter, ctx.inline_payload, sizeof(inter));
        return inter;
    }

    [[nodiscard]] static kernel::ActionRequest ToWorldActionRequest(
        const ParsedCommandContextPOD& ctx,
        kernel::WorldAddress address,
        kernel::PersistentIdentity actor,
        kernel::RuleId rule_id,
        kernel::PersistentIdentity target = {}
    ) {
        kernel::ActionRequest req{};
        req.address = address;
        req.actor = actor;
        req.target = target.IsValid() ? target : actor;
        req.rule_id = rule_id;
        req.request_id = (static_cast<u64>(ctx.header.sender_guid) << 16) ^
                         static_cast<u64>(ctx.header.seq_id);
        return req;
    }

private:
    struct DedupEntry {
        u64 sender_guid{0};
        u32 session_idx{0};
        u32 seq_id{0};
        bool occupied{false};
    };

    [[nodiscard]] bool IsDuplicate(u32 session_idx, u64 sender_guid, u32 seq_id) const noexcept {
        for (const auto& e : deduplication_window_) {
            if (e.occupied && e.session_idx == session_idx &&
                e.sender_guid == sender_guid && e.seq_id == seq_id) {
                return true;
            }
        }
        return false;
    }

    void RecordAccepted(u32 session_idx, u64 sender_guid, u32 seq_id) noexcept {
        deduplication_window_[dedup_cursor_] = DedupEntry{sender_guid, session_idx, seq_id, true};
        dedup_cursor_ = (dedup_cursor_ + 1) % deduplication_window_.size();
    }

    CommandValidationPolicy policy_{};
    std::vector<DedupEntry> deduplication_window_;
    usize dedup_cursor_{0};
};

} // namespace worldloom::external
