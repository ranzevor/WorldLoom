#include "worldloom/protocol/command.hpp"
#include "worldloom/protocol/command_deserializer.hpp"
#include "worldloom/core/error_codes.hpp"
#include <cassert>
#include <chrono>
#include <cmath>
#include <iostream>
#include <limits>
#include <vector>

using namespace worldloom::core;
using namespace worldloom::protocol;

void TestCommandHeaderAndPayloadLayout() {
    std::cout << "[Test] Running TestCommandHeaderAndPayloadLayout..." << std::endl;

    // 1. CommandPduHeader
    static_assert(sizeof(CommandPduHeader) == 24);
    static_assert(alignof(CommandPduHeader) == 1);
    assert(offsetof(CommandPduHeader, rpc_method_id) == 0);
    assert(offsetof(CommandPduHeader, call_flags) == 2);
    assert(offsetof(CommandPduHeader, correlation_id) == 4);
    assert(offsetof(CommandPduHeader, sender_actor_idx) == 8);
    assert(offsetof(CommandPduHeader, sender_actor_gen) == 12);
    assert(offsetof(CommandPduHeader, timeout_ticks) == 16);
    assert(offsetof(CommandPduHeader, payload_checksum) == 20);

    // 2. Specific Payloads
    static_assert(sizeof(CmdMoveIntentPayload) == 16);
    assert(offsetof(CmdMoveIntentPayload, target_velocity) == 0);
    assert(offsetof(CmdMoveIntentPayload, target_heading_rad) == 8);
    assert(offsetof(CmdMoveIntentPayload, sprint_effort) == 12);

    static_assert(sizeof(CmdSubmitTxPayloadHeader) == 16);
    assert(offsetof(CmdSubmitTxPayloadHeader, base_world_revision) == 0);
    assert(offsetof(CmdSubmitTxPayloadHeader, read_set_count) == 8);
    assert(offsetof(CmdSubmitTxPayloadHeader, write_set_count) == 10);
    assert(offsetof(CmdSubmitTxPayloadHeader, patch_bytes_len) == 12);

    static_assert(sizeof(CmdSpawnEntityPayload) == 48);
    assert(offsetof(CmdSpawnEntityPayload, class_revision_hash) == 0);
    assert(offsetof(CmdSpawnEntityPayload, initial_position) == 32);
    assert(offsetof(CmdSpawnEntityPayload, owner_player_id) == 44);

    static_assert(sizeof(CmdInteractEntityPayload) == 16);
    assert(offsetof(CmdInteractEntityPayload, target_handle_idx) == 0);
    assert(offsetof(CmdInteractEntityPayload, target_handle_gen) == 4);
    assert(offsetof(CmdInteractEntityPayload, action_id) == 8);
    assert(offsetof(CmdInteractEntityPayload, parameter) == 12);

    // 3. RpcResponseHeader & ConflictReportPayload
    static_assert(sizeof(RpcResponseHeader) == 24);
    assert(offsetof(RpcResponseHeader, correlation_id) == 0);
    assert(offsetof(RpcResponseHeader, response_code) == 4);
    assert(offsetof(RpcResponseHeader, reserved_flags) == 6);
    assert(offsetof(RpcResponseHeader, committed_revision) == 8);
    assert(offsetof(RpcResponseHeader, execution_duration_us) == 16);
    assert(offsetof(RpcResponseHeader, detail_payload_len) == 20);

    static_assert(sizeof(ConflictReportPayload) == 24);
    assert(offsetof(ConflictReportPayload, conflict_entity_idx) == 0);
    assert(offsetof(ConflictReportPayload, conflict_comp_type_id) == 4);
    assert(offsetof(ConflictReportPayload, conflict_field_id) == 6);
    assert(offsetof(ConflictReportPayload, transaction_read_rev) == 8);
    assert(offsetof(ConflictReportPayload, current_world_rev) == 16);

    // 4. ParsedCommandContextPOD
    static_assert(sizeof(ParsedCommandContextPOD) == 64);
    static_assert(alignof(ParsedCommandContextPOD) == 64);

    std::cout << "  -> Passed TestCommandHeaderAndPayloadLayout." << std::endl;
}

void TestCommandCodecRoundtrip() {
    std::cout << "[Test] Running TestCommandCodecRoundtrip..." << std::endl;

    // 1. 构造一个 CmdMoveIntent 命令包
    CommandPduHeader host_cmd{};
    host_cmd.rpc_method_id    = static_cast<u16>(RpcMethodId::METHOD_MOVE_INTENT);
    host_cmd.call_flags       = static_cast<u16>(CommandCallFlags::FLAG_SYNC_ACK | CommandCallFlags::FLAG_IDEMPOTENT);
    host_cmd.correlation_id   = 0x12345678u;
    host_cmd.sender_actor_idx = 42;
    host_cmd.sender_actor_gen = 1;
    host_cmd.timeout_ticks    = 60;
    host_cmd.payload_checksum = 0xABCDEF01u;

    CmdMoveIntentPayload move_payload{};
    move_payload.target_velocity[0] = 3.5f;
    move_payload.target_velocity[1] = -2.0f;
    move_payload.target_heading_rad = 1.5707963f;
    move_payload.sprint_effort      = 0.8f;

    std::array<u8, 128> wire_buf{};
    auto encode_res = EncodeCommandPayload(
        host_cmd,
        std::span<const u8>(reinterpret_cast<const u8*>(&move_payload), sizeof(CmdMoveIntentPayload)),
        wire_buf
    );

    assert(encode_res.IsOk());
    assert(encode_res.Value() == sizeof(CommandPduHeader) + sizeof(CmdMoveIntentPayload));

    // 2. 解码并验证
    auto parse_res = ParseCommandPayload(std::span<const u8>(wire_buf.data(), encode_res.Value()));
    assert(parse_res.IsOk());

    const auto& parsed = parse_res.Value();
    assert(parsed.header.rpc_method_id == host_cmd.rpc_method_id);
    assert(parsed.header.call_flags == host_cmd.call_flags);
    assert(parsed.header.correlation_id == host_cmd.correlation_id);
    assert(parsed.header.sender_actor_idx == host_cmd.sender_actor_idx);
    assert(parsed.header.sender_actor_gen == host_cmd.sender_actor_gen);
    assert(parsed.header.timeout_ticks == host_cmd.timeout_ticks);
    assert(parsed.header.payload_checksum == host_cmd.payload_checksum);

    assert(parsed.payload.size() == sizeof(CmdMoveIntentPayload));
    CmdMoveIntentPayload decoded_move{};
    std::memcpy(&decoded_move, parsed.payload.data(), sizeof(CmdMoveIntentPayload));
    assert(std::abs(decoded_move.target_velocity[0] - 3.5f) < 1e-6f);
    assert(std::abs(decoded_move.target_velocity[1] - (-2.0f)) < 1e-6f);
    assert(std::abs(decoded_move.target_heading_rad - 1.5707963f) < 1e-6f);
    assert(std::abs(decoded_move.sprint_effort - 0.8f) < 1e-6f);

    // 3. 构造 RPC 响应包与 ConflictReportPayload 验证
    RpcResponseHeader resp_hdr{};
    resp_hdr.correlation_id = host_cmd.correlation_id;
    resp_hdr.response_code = static_cast<u16>(ErrorCode::ERR_OCC_CONFLICT);
    resp_hdr.reserved_flags = 0;
    resp_hdr.committed_revision = 105;
    resp_hdr.execution_duration_us = 45;
    resp_hdr.detail_payload_len = sizeof(ConflictReportPayload);

    ConflictReportPayload conflict{};
    conflict.conflict_entity_idx = 42;
    conflict.conflict_comp_type_id = 7;
    conflict.conflict_field_id = 2;
    conflict.transaction_read_rev = 100;
    conflict.current_world_rev = 105;

    std::array<u8, 128> resp_wire_buf{};
    auto resp_enc_res = EncodeRpcResponse(
        resp_hdr,
        std::span<const u8>(reinterpret_cast<const u8*>(&conflict), sizeof(ConflictReportPayload)),
        resp_wire_buf
    );

    assert(resp_enc_res.IsOk());
    assert(resp_enc_res.Value() == sizeof(RpcResponseHeader) + sizeof(ConflictReportPayload));

    auto resp_parse_res = ParseRpcResponse(std::span<const u8>(resp_wire_buf.data(), resp_enc_res.Value()));
    assert(resp_parse_res.IsOk());

    const auto& parsed_resp = resp_parse_res.Value();
    assert(parsed_resp.header.correlation_id == host_cmd.correlation_id);
    assert(parsed_resp.header.response_code == static_cast<u16>(ErrorCode::ERR_OCC_CONFLICT));
    assert(parsed_resp.header.committed_revision == 105);
    assert(parsed_resp.header.execution_duration_us == 45);
    assert(parsed_resp.header.detail_payload_len == sizeof(ConflictReportPayload));

    ConflictReportPayload decoded_conflict{};
    std::memcpy(&decoded_conflict, parsed_resp.detail_payload.data(), sizeof(ConflictReportPayload));
    assert(decoded_conflict.conflict_entity_idx == 42);
    assert(decoded_conflict.conflict_comp_type_id == 7);
    assert(decoded_conflict.conflict_field_id == 2);
    assert(decoded_conflict.transaction_read_rev == 100);
    assert(decoded_conflict.current_world_rev == 105);

    std::cout << "  -> Passed TestCommandCodecRoundtrip." << std::endl;
}

void TestMoveIntentValidationAndSanitization() {
    std::cout << "[Test] Running TestMoveIntentValidationAndSanitization..." << std::endl;

    CommandDeserializerValidator validator;

    // 1. 正常移动意图 (v = [3.0, 4.0], ||v|| = 5.0 <= 12.0)
    {
        CommandPduHeader host_cmd{};
        host_cmd.rpc_method_id = static_cast<u16>(RpcMethodId::METHOD_MOVE_INTENT);
        host_cmd.correlation_id = 1;
        host_cmd.sender_actor_idx = 100;
        host_cmd.sender_actor_gen = 1;

        CmdMoveIntentPayload move{};
        move.target_velocity[0] = 3.0f;
        move.target_velocity[1] = 4.0f;
        move.target_heading_rad = 0.0f;
        move.sprint_effort = 0.5f;

        std::array<u8, 64> wire_buf{};
        auto enc = EncodeCommandPayload(host_cmd, std::span<const u8>(reinterpret_cast<const u8*>(&move), sizeof(move)), wire_buf);
        assert(enc.IsOk());

        ParsedCommandContextPOD ctx{};
        ErrorCode err = validator.DeserializeAndValidate(std::span<const u8>(wire_buf.data(), enc.Value()), 1, ctx);
        assert(err == ErrorCode::SUCCESS);
        assert(ctx.validation_status == 0);
        assert(ctx.session_idx == 1);
        assert(ctx.target_handle_idx == 100);
    }

    // 2. 注入 NaN 畸形浮点数测试
    {
        CommandPduHeader host_cmd{};
        host_cmd.rpc_method_id = static_cast<u16>(RpcMethodId::METHOD_MOVE_INTENT);
        host_cmd.correlation_id = 2;
        host_cmd.sender_actor_idx = 100;
        host_cmd.sender_actor_gen = 1;

        CmdMoveIntentPayload move{};
        move.target_velocity[0] = std::numeric_limits<f32>::quiet_NaN();
        move.target_velocity[1] = 0.0f;
        move.target_heading_rad = 0.0f;
        move.sprint_effort = 0.5f;

        std::array<u8, 64> wire_buf{};
        auto enc = EncodeCommandPayload(host_cmd, std::span<const u8>(reinterpret_cast<const u8*>(&move), sizeof(move)), wire_buf);
        assert(enc.IsOk());

        ParsedCommandContextPOD ctx{};
        ErrorCode err = validator.DeserializeAndValidate(std::span<const u8>(wire_buf.data(), enc.Value()), 1, ctx);
        assert(err == ErrorCode::ERR_CMD_VALUE_NAN_INF);
        assert(ctx.validation_status == static_cast<u8>(ErrorCode::ERR_CMD_VALUE_NAN_INF));
    }

    // 3. 注入超速作弊数据 (||v|| = 200.0 m/s > 12.0 m/s)
    {
        CommandPduHeader host_cmd{};
        host_cmd.rpc_method_id = static_cast<u16>(RpcMethodId::METHOD_MOVE_INTENT);
        host_cmd.correlation_id = 3;
        host_cmd.sender_actor_idx = 100;
        host_cmd.sender_actor_gen = 1;

        CmdMoveIntentPayload move{};
        move.target_velocity[0] = 200.0f;
        move.target_velocity[1] = 0.0f;
        move.target_heading_rad = 0.0f;
        move.sprint_effort = 1.0f;

        std::array<u8, 64> wire_buf{};
        auto enc = EncodeCommandPayload(host_cmd, std::span<const u8>(reinterpret_cast<const u8*>(&move), sizeof(move)), wire_buf);
        assert(enc.IsOk());

        ParsedCommandContextPOD ctx{};
        ErrorCode err = validator.DeserializeAndValidate(std::span<const u8>(wire_buf.data(), enc.Value()), 1, ctx);
        assert(err == ErrorCode::ERR_CMD_VALUE_NAN_INF);
        assert(ctx.validation_status == static_cast<u8>(ErrorCode::ERR_CMD_VALUE_NAN_INF));
    }

    std::cout << "  -> Passed TestMoveIntentValidationAndSanitization." << std::endl;
}

void TestIdempotencySlidingWindow() {
    std::cout << "[Test] Running TestIdempotencySlidingWindow..." << std::endl;

    CommandDeserializerValidator validator;

    CommandPduHeader cmd{};
    cmd.rpc_method_id = static_cast<u16>(RpcMethodId::METHOD_SUBMIT_TRANSACTION);
    cmd.call_flags = static_cast<u16>(CommandCallFlags::FLAG_IDEMPOTENT);
    cmd.correlation_id = 8888;
    cmd.sender_actor_idx = 10;
    cmd.sender_actor_gen = 1;

    CmdSubmitTxPayloadHeader tx_hdr{};
    tx_hdr.base_world_revision = 50;
    tx_hdr.read_set_count = 1;
    tx_hdr.write_set_count = 1;
    tx_hdr.patch_bytes_len = 0;

    std::array<u8, 64> wire_buf{};
    auto enc = EncodeCommandPayload(cmd, std::span<const u8>(reinterpret_cast<const u8*>(&tx_hdr), sizeof(tx_hdr)), wire_buf);
    assert(enc.IsOk());

    // 1. 第一次提交：应该成功通过
    ParsedCommandContextPOD ctx{};
    ErrorCode err = validator.DeserializeAndValidate(std::span<const u8>(wire_buf.data(), enc.Value()), 1, ctx);
    assert(err == ErrorCode::SUCCESS);

    // 模拟服务端执行完成并记录应答
    RpcResponseHeader resp{};
    resp.correlation_id = 8888;
    resp.response_code = 0;
    resp.committed_revision = 51;
    validator.RecordIdempotentResponse(cmd, resp, 100);

    // 2. 连续模拟 99 次重试调用：应该全部被拦截为幂等重放
    for (int i = 0; i < 99; ++i) {
        ParsedCommandContextPOD retry_ctx{};
        ErrorCode retry_err = validator.DeserializeAndValidate(std::span<const u8>(wire_buf.data(), enc.Value()), 1, retry_ctx);
        assert(retry_err == ErrorCode::ERR_CMD_DUPLICATE_REPLAY);
    }

    std::cout << "  -> Passed TestIdempotencySlidingWindow." << std::endl;
}

void TestMalformedCommandPayload() {
    std::cout << "[Test] Running TestMalformedCommandPayload..." << std::endl;

    CommandDeserializerValidator validator;
    ParsedCommandContextPOD ctx{};

    // 1. 小于 24 字节短包
    std::array<u8, 16> short_buf{};
    ErrorCode err1 = validator.DeserializeAndValidate(short_buf, 1, ctx);
    assert(err1 == ErrorCode::ERR_PROTOCOL_MALFORMED_PDU);

    // 2. 空切片
    ErrorCode err2 = validator.DeserializeAndValidate(std::span<const u8>{}, 1, ctx);
    assert(err2 == ErrorCode::ERR_PROTOCOL_MALFORMED_PDU);

    std::cout << "  -> Passed TestMalformedCommandPayload." << std::endl;
}

void TestHighThroughputCommandStress() {
    std::cout << "[Test] Running TestHighThroughputCommandStress (100,000 iterations)..." << std::endl;

    CommandDeserializerValidator validator;

    CommandPduHeader host_cmd{};
    host_cmd.rpc_method_id = static_cast<u16>(RpcMethodId::METHOD_MOVE_INTENT);
    host_cmd.correlation_id = 1;
    host_cmd.sender_actor_idx = 100;
    host_cmd.sender_actor_gen = 1;

    CmdMoveIntentPayload move{};
    move.target_velocity[0] = 1.0f;
    move.target_velocity[1] = 0.5f;
    move.target_heading_rad = 0.25f;
    move.sprint_effort = 0.3f;

    std::array<u8, 64> wire_buf{};
    auto enc = EncodeCommandPayload(host_cmd, std::span<const u8>(reinterpret_cast<const u8*>(&move), sizeof(move)), wire_buf);
    assert(enc.IsOk());

    const size_t kIterations = 100000;
    ParsedCommandContextPOD ctx{};

    auto start_time = std::chrono::steady_clock::now();

    for (size_t i = 0; i < kIterations; ++i) {
        ErrorCode err = validator.DeserializeAndValidate(std::span<const u8>(wire_buf.data(), enc.Value()), 1, ctx);
        assert(err == ErrorCode::SUCCESS);
    }

    auto end_time = std::chrono::steady_clock::now();
    auto elapsed_ms = std::chrono::duration_cast<std::chrono::milliseconds>(end_time - start_time).count();

    std::cout << "  -> Processed " << kIterations << " command validations in " << elapsed_ms << " ms." << std::endl;
    if (elapsed_ms > 0) {
        std::cout << "  -> Throughput: " << (kIterations * 1000 / elapsed_ms) << " commands/sec." << std::endl;
    }
    std::cout << "  -> Passed TestHighThroughputCommandStress." << std::endl;
}

int main() {
    std::cout << "=================================================" << std::endl;
    std::cout << "  WorldLoom Protocol Spec 26 Command & RPC Test Suite" << std::endl;
    std::cout << "=================================================" << std::endl;

    TestCommandHeaderAndPayloadLayout();
    TestCommandCodecRoundtrip();
    TestMoveIntentValidationAndSanitization();
    TestIdempotencySlidingWindow();
    TestMalformedCommandPayload();
    TestHighThroughputCommandStress();

    std::cout << "=================================================" << std::endl;
    std::cout << "  ALL COMMAND & RPC TESTS PASSED!" << std::endl;
    std::cout << "=================================================" << std::endl;
    return 0;
}
