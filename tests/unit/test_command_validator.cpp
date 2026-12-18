#include <worldloom/external/command_validator.hpp>
#include "../support/performance_check.hpp"

#include <cassert>
#include <cmath>
#include <iostream>
#include <limits>
#include <span>
#include <vector>

using namespace worldloom::core;
using namespace worldloom::external;

namespace {

std::vector<u8> BuildMoveIntentPacket(
    u32 seq_id,
    u64 sender_guid,
    f32 dx,
    f32 dy,
    f32 angle,
    u32 flags,
    bool with_crc = true
) {
    std::vector<u8> buffer(sizeof(CommandPduHeaderPOD) + 16);
    auto* hdr = reinterpret_cast<CommandPduHeaderPOD*>(buffer.data());
    hdr->magic = CommandDeserializerValidator::kMagicWord;
    hdr->version = CommandDeserializerValidator::kProtocolVersion;
    hdr->cmd_type = static_cast<u16>(CommandType::CMD_MOVE_INTENT);
    hdr->seq_id = seq_id;
    hdr->sender_guid = sender_guid;
    hdr->payload_len = 16;
    hdr->checksum_crc16 = 0;

    f32* move_data = reinterpret_cast<f32*>(buffer.data() + sizeof(CommandPduHeaderPOD));
    move_data[0] = dx;
    move_data[1] = dy;
    move_data[2] = angle;
    u32* flags_ptr = reinterpret_cast<u32*>(buffer.data() + sizeof(CommandPduHeaderPOD) + 12);
    *flags_ptr = flags;

    if (with_crc) {
        std::span<const u8> payload_span(buffer.data() + sizeof(CommandPduHeaderPOD), 16);
        hdr->checksum_crc16 = CommandDeserializerValidator::ComputeCRC16(payload_span);
    }
    return buffer;
}

void TestMemoryLayoutAndStaticAssertions() {
    std::cout << "[Test 1] Testing Command POD Memory Layout...\n";
    static_assert(sizeof(CommandPduHeaderPOD) == 24);
    static_assert(sizeof(ParsedCommandContextPOD) == 64);
    static_assert(alignof(ParsedCommandContextPOD) == 64);
}

void TestValidAndMaliciousDefense() {
    std::cout << "[Test 2] Testing Valid Command Parsing & Defense...\n";

    CommandDeserializerValidator validator;
    ParsedCommandContextPOD ctx{};

    const auto ok_pkt = BuildMoveIntentPacket(100, 0x123456789ABCDEF0ULL, 1.0f, 0.0f, 0.785f, 0x01);
    assert(validator.DeserializeAndValidate(ok_pkt, 42, ctx));
    assert(ctx.IsValid() && ctx.GetStatus() == CommandValidationStatus::VALID);
    const auto move = CommandDeserializerValidator::DecodeMoveIntent(ctx);
    assert(std::abs(move.dx - 1.0f) < 1e-5f && move.action_flags == 0x01);

    // Bridge to WorldActionRequest
    const auto req = CommandDeserializerValidator::ToWorldActionRequest(
        ctx, worldloom::kernel::WorldAddress{1, 1}, worldloom::kernel::PersistentIdentity{42}, 7);
    assert(req.address == (worldloom::kernel::WorldAddress{1, 1}) && req.rule_id == 7 && req.request_id != 0);

    // Reject NaN / Inf / speed cheat / magic / CRC / replay
    const auto nan_pkt = BuildMoveIntentPacket(101, 1, std::numeric_limits<f32>::quiet_NaN(), 0, 0, 0);
    assert(!validator.DeserializeAndValidate(nan_pkt, 1, ctx) &&
           ctx.GetStatus() == CommandValidationStatus::ERR_FLOATING_NAN_INF);

    const auto fast_pkt = BuildMoveIntentPacket(102, 1, 200.0f, 0, 0, 0);
    assert(!validator.DeserializeAndValidate(fast_pkt, 1, ctx) &&
           ctx.GetStatus() == CommandValidationStatus::ERR_SPEED_CHEAT);

    auto crc_pkt = BuildMoveIntentPacket(103, 1, 3.0f, 4.0f, 1.57f, 0);
    crc_pkt[sizeof(CommandPduHeaderPOD) + 2] ^= 0xFF;
    assert(!validator.DeserializeAndValidate(crc_pkt, 1, ctx) &&
           ctx.GetStatus() == CommandValidationStatus::ERR_CHECKSUM_MISMATCH);

    const auto rep1 = BuildMoveIntentPacket(500, 1, 2.0f, 2.0f, 0, 0);
    assert(validator.DeserializeAndValidate(rep1, 1, ctx));
    assert(!validator.DeserializeAndValidate(rep1, 1, ctx) &&
           ctx.GetStatus() == CommandValidationStatus::ERR_REPLAY_DUPLICATE);
}

void TestConfigurablePolicyAndInfiniteWorld() {
    std::cout << "[Test 3] Testing Configurable Policy (Negative/Arbitrary Coordinates Allowed)...\n";
    CommandValidationPolicy policy{};
    policy.enforce_world_bounds = true;
    policy.min_coord = -100000.0f;
    policy.max_coord = 100000.0f;
    policy.max_speed_limit = 50.0f;
    policy.dedup_window_size = 64;
    CommandDeserializerValidator validator(policy);

    ParsedCommandContextPOD ctx{};
    const auto neg_pkt = BuildMoveIntentPacket(1, 9, -20.0f, -15.0f, 0.0f, 0);
    assert(validator.DeserializeAndValidate(neg_pkt, 1, ctx));
}

} // namespace

int main() {
    TestMemoryLayoutAndStaticAssertions();
    TestValidAndMaliciousDefense();
    TestConfigurablePolicyAndInfiniteWorld();
    std::cout << "ALL COMMAND VALIDATOR TESTS PASSED!\n";
    return 0;
}
