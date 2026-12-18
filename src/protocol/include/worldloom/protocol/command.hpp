#pragma once

#include "header.hpp"
#include "worldloom/core/types.hpp"
#include "worldloom/core/error_codes.hpp"
#include <array>
#include <cstring>
#include <span>

namespace worldloom::protocol {

using namespace worldloom::core;

// Spec 26 强类型命令与 RPC 方法注册表 (Method IDs)
enum class RpcMethodId : u16 {
    METHOD_UNKNOWN             = 0x0000,
    METHOD_MOVE_INTENT         = 0x0101, // CMD_MOVE_INTENT: 高频玩家移动意图输入 (16B)
    METHOD_SUBMIT_TRANSACTION  = 0x0102, // CMD_SUBMIT_TRANSACTION: 原子 OCC 事务提交 (变长)
    METHOD_SPAWN_ENTITY        = 0x0103, // CMD_SPAWN_ENTITY: 实体动态实例化指令 (48B)
    METHOD_INTERACT_ENTITY     = 0x0104, // CMD_INTERACT_ENTITY: 空间实体交互 (16B)
    METHOD_MCP_INVOKE          = 0x0105  // CMD_MCP_INVOKE: MCP 外部创作者工具调用 (变长)
};

// 命令调用标记位 (Call Flags)
enum class CommandCallFlags : u16 {
    NONE           = 0x0000,
    FLAG_SYNC_ACK  = 0x0001, // 需要服务端显式返回点对点 ACK
    FLAG_IDEMPOTENT= 0x0002  // 幂等指令，支持重放去重与缓存应答
};

[[nodiscard]] constexpr CommandCallFlags operator|(CommandCallFlags a, CommandCallFlags b) noexcept {
    return static_cast<CommandCallFlags>(static_cast<u16>(a) | static_cast<u16>(b));
}

[[nodiscard]] constexpr bool HasFlag(CommandCallFlags val, CommandCallFlags flag) noexcept {
    return (static_cast<u16>(val) & static_cast<u16>(flag)) != 0;
}

#pragma pack(push, 1)

// Spec 26 定长 24 字节通用命令头 (CommandPduHeader)
struct CommandPduHeader {
    u16 rpc_method_id;          // 0x00..0x01: RPC 方法编号 (RpcMethodId) (2B)
    u16 call_flags;             // 0x02..0x03: 调用标记位 (CommandCallFlags) (2B)
    u32 correlation_id;         // 0x04..0x07: 请求关联 ID (用于异步匹配响应) (4B)
    u32 sender_actor_idx;       // 0x08..0x0B: 发起主体实体槽位索引 (4B)
    u32 sender_actor_gen;       // 0x0C..0x0F: 发起主体实体代际 (4B)
    u32 timeout_ticks;          // 0x10..0x13: 超时最大有效 Tick 跨度 (4B)
    u32 payload_checksum;       // 0x14..0x17: 方法专有参数校验和 (4B)

    [[nodiscard]] constexpr RpcMethodId GetMethodId() const noexcept {
        return static_cast<RpcMethodId>(rpc_method_id);
    }

    [[nodiscard]] constexpr CommandCallFlags GetCallFlags() const noexcept {
        return static_cast<CommandCallFlags>(call_flags);
    }
};

static_assert(sizeof(CommandPduHeader) == 24, "CommandPduHeader must be exactly 24 bytes");
static_assert(offsetof(CommandPduHeader, rpc_method_id) == 0, "rpc_method_id offset must be 0");
static_assert(offsetof(CommandPduHeader, call_flags) == 2, "call_flags offset must be 2");
static_assert(offsetof(CommandPduHeader, correlation_id) == 4, "correlation_id offset must be 4");
static_assert(offsetof(CommandPduHeader, sender_actor_idx) == 8, "sender_actor_idx offset must be 8");
static_assert(offsetof(CommandPduHeader, sender_actor_gen) == 12, "sender_actor_gen offset must be 12");
static_assert(offsetof(CommandPduHeader, timeout_ticks) == 16, "timeout_ticks offset must be 16");
static_assert(offsetof(CommandPduHeader, payload_checksum) == 20, "payload_checksum offset must be 20");
static_assert(TriviallyCopyablePOD<CommandPduHeader>, "CommandPduHeader must be standard layout POD");

// CMD_MOVE_INTENT: 移动意图专有载荷 (16 Bytes)
struct CmdMoveIntentPayload {
    f32 target_velocity[2]; // 0x00..0x07: 期望移动速度向量 (dx, dy) (8B)
    f32 target_heading_rad; // 0x08..0x0B: 目标朝向弧度 [-π, π] (4B)
    f32 sprint_effort;      // 0x0C..0x0F: 冲刺精力分配标量 [0.0, 1.0] (4B)
};

static_assert(sizeof(CmdMoveIntentPayload) == 16, "CmdMoveIntentPayload must be exactly 16 bytes");
static_assert(offsetof(CmdMoveIntentPayload, target_velocity) == 0, "target_velocity offset must be 0");
static_assert(offsetof(CmdMoveIntentPayload, target_heading_rad) == 8, "target_heading_rad offset must be 8");
static_assert(offsetof(CmdMoveIntentPayload, sprint_effort) == 12, "sprint_effort offset must be 12");
static_assert(TriviallyCopyablePOD<CmdMoveIntentPayload>, "CmdMoveIntentPayload must be standard layout POD");

// CMD_SUBMIT_TRANSACTION: OCC 事务提交帧头 (16 Bytes)
struct CmdSubmitTxPayloadHeader {
    u64 base_world_revision;    // 0x00..0x07: 事务所依据的历史基准版本号 (8B)
    u16 read_set_count;         // 0x08..0x09: 读取集坐标项数量 (2B)
    u16 write_set_count;        // 0x0A..0x0B: 写入集坐标项数量 (2B)
    u32 patch_bytes_len;        // 0x0C..0x0F: 补丁流总字节数 (4B)
};

static_assert(sizeof(CmdSubmitTxPayloadHeader) == 16, "CmdSubmitTxPayloadHeader must be exactly 16 bytes");
static_assert(offsetof(CmdSubmitTxPayloadHeader, base_world_revision) == 0, "base_world_revision offset must be 0");
static_assert(offsetof(CmdSubmitTxPayloadHeader, read_set_count) == 8, "read_set_count offset must be 8");
static_assert(offsetof(CmdSubmitTxPayloadHeader, write_set_count) == 10, "write_set_count offset must be 10");
static_assert(offsetof(CmdSubmitTxPayloadHeader, patch_bytes_len) == 12, "patch_bytes_len offset must be 12");
static_assert(TriviallyCopyablePOD<CmdSubmitTxPayloadHeader>, "CmdSubmitTxPayloadHeader must be standard layout POD");

// CMD_SPAWN_ENTITY: 实体动态生成指令 (48 Bytes)
struct CmdSpawnEntityPayload {
    u8  class_revision_hash[32]; // 0x00..0x1F: 不可变类快照 SHA-256 哈希标识 (32B)
    f32 initial_position[3];     // 0x20..0x2B: 初始空间物理三维坐标 (X, Y, Z) (12B)
    u32 owner_player_id;         // 0x2C..0x2F: 归属玩家/Agent ID (4B)
};

static_assert(sizeof(CmdSpawnEntityPayload) == 48, "CmdSpawnEntityPayload must be exactly 48 bytes");
static_assert(offsetof(CmdSpawnEntityPayload, class_revision_hash) == 0, "class_revision_hash offset must be 0");
static_assert(offsetof(CmdSpawnEntityPayload, initial_position) == 32, "initial_position offset must be 32");
static_assert(offsetof(CmdSpawnEntityPayload, owner_player_id) == 44, "owner_player_id offset must be 44");
static_assert(TriviallyCopyablePOD<CmdSpawnEntityPayload>, "CmdSpawnEntityPayload must be standard layout POD");

// CMD_INTERACT_ENTITY: 空间实体交互操作 (16 Bytes)
struct CmdInteractEntityPayload {
    u32 target_handle_idx;       // 0x00..0x03: 目标实体槽位索引 (4B)
    u32 target_handle_gen;       // 0x04..0x07: 目标实体代际 (4B)
    u32 action_id;               // 0x08..0x0B: 交互行为类别 ID (4B)
    u32 parameter;               // 0x0C..0x0F: 交互附加参数 (4B)
};

static_assert(sizeof(CmdInteractEntityPayload) == 16, "CmdInteractEntityPayload must be exactly 16 bytes");
static_assert(offsetof(CmdInteractEntityPayload, target_handle_idx) == 0, "target_handle_idx offset must be 0");
static_assert(offsetof(CmdInteractEntityPayload, target_handle_gen) == 4, "target_handle_gen offset must be 4");
static_assert(offsetof(CmdInteractEntityPayload, action_id) == 8, "action_id offset must be 8");
static_assert(offsetof(CmdInteractEntityPayload, parameter) == 12, "parameter offset must be 12");
static_assert(TriviallyCopyablePOD<CmdInteractEntityPayload>, "CmdInteractEntityPayload must be standard layout POD");

// Spec 26 定长 24 字节 RPC 响应头 (RpcResponseHeader)
struct RpcResponseHeader {
    u32 correlation_id;         // 0x00..0x03: 对应请求的 correlation_id (4B)
    u16 response_code;          // 0x04..0x05: 执行状态码 (0: SUCCESS, 其它见 ErrorCode) (2B)
    u16 reserved_flags;         // 0x06..0x07: 预留标记位 (2B)
    u64 committed_revision;     // 0x08..0x0F: 提交后的全局世界版本号 (8B)
    u32 execution_duration_us;  // 0x10..0x13: 服务端内核执行耗时 (微秒) (4B)
    u32 detail_payload_len;     // 0x14..0x17: 附加错误或详情 Payload 长度 (4B)

    [[nodiscard]] constexpr bool IsSuccess() const noexcept {
        return response_code == 0;
    }
};

static_assert(sizeof(RpcResponseHeader) == 24, "RpcResponseHeader must be exactly 24 bytes");
static_assert(offsetof(RpcResponseHeader, correlation_id) == 0, "correlation_id offset must be 0");
static_assert(offsetof(RpcResponseHeader, response_code) == 4, "response_code offset must be 4");
static_assert(offsetof(RpcResponseHeader, reserved_flags) == 6, "reserved_flags offset must be 6");
static_assert(offsetof(RpcResponseHeader, committed_revision) == 8, "committed_revision offset must be 8");
static_assert(offsetof(RpcResponseHeader, execution_duration_us) == 16, "execution_duration_us offset must be 16");
static_assert(offsetof(RpcResponseHeader, detail_payload_len) == 20, "detail_payload_len offset must be 20");
static_assert(TriviallyCopyablePOD<RpcResponseHeader>, "RpcResponseHeader must be standard layout POD");

// 事务冲突详情报告载荷 (ConflictReportPayload: 24 Bytes)
struct ConflictReportPayload {
    u32 conflict_entity_idx;    // 0x00..0x03: 发生读写冲突的实体索引 (4B)
    u16 conflict_comp_type_id;  // 0x04..0x05: 发生冲突的组件类型 ID (2B)
    u16 conflict_field_id;      // 0x06..0x07: 发生冲突的具体字段 ID (2B)
    u64 transaction_read_rev;   // 0x08..0x0F: 事务读取时引用的版本号 (8B)
    u64 current_world_rev;      // 0x10..0x17: 内核当前的最新版本号 (8B)
};

static_assert(sizeof(ConflictReportPayload) == 24, "ConflictReportPayload must be exactly 24 bytes");
static_assert(offsetof(ConflictReportPayload, conflict_entity_idx) == 0, "conflict_entity_idx offset must be 0");
static_assert(offsetof(ConflictReportPayload, conflict_comp_type_id) == 4, "conflict_comp_type_id offset must be 4");
static_assert(offsetof(ConflictReportPayload, conflict_field_id) == 6, "conflict_field_id offset must be 6");
static_assert(offsetof(ConflictReportPayload, transaction_read_rev) == 8, "transaction_read_rev offset must be 8");
static_assert(offsetof(ConflictReportPayload, current_world_rev) == 16, "current_world_rev offset must be 16");
static_assert(TriviallyCopyablePOD<ConflictReportPayload>, "ConflictReportPayload must be standard layout POD");

#pragma pack(pop)

} // namespace worldloom::protocol
