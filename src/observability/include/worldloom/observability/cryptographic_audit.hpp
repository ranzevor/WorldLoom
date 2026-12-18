#pragma once

#include "worldloom/core/types.hpp"
#include "worldloom/core/error_codes.hpp"
#include "worldloom/kernel/class_revision.hpp" // For worldloom::kernel::SHA256
#include <span>
#include <array>
#include <cstring>
#include <vector>
#include <algorithm>

namespace worldloom::observability {

enum class AuditOpcode : core::u16 {
    OP_CREATOR_SPAWN_CLASS = 0x0001, // 创作者注册新类版本
    OP_OCC_ADMIN_OVERRIDE  = 0x0002, // 管理员强制提交事务
    OP_WASM_SECURITY_FAULT = 0x0003, // Wasm 沙箱内存/越界违规
    OP_2PC_CROSS_SHARD_TX  = 0x0004, // 跨服分布式漫游事务
    OP_SYSTEM_CONFIG_MUT   = 0x0005  // 系统核心配置动态变更
};

#pragma pack(push, 1)
struct alignas(64) AuditLogEntryPOD {
    core::u64 sequence_id;             // 当前账本实例的追加序号，Reset 后从 1 重新发行 (8B)
    core::u32 timestamp_tick;          // 发生时的世界 Tick (4B)
    core::u16 action_opcode;           // 审计操作类型枚举 (2B)
    core::u16 payload_bytes_len;       // 附加数据载荷长度 (2B)
    core::u64 actor_guid;              // 操作发起者全局唯一 GUID (8B)
    std::array<core::u8, 16> payload_sha_half; // 载荷 SHA-256 截断校验码 (16B)
    std::array<core::u8, 16> prev_entry_hash_prefix; // 前序条目哈希前缀 (16B)
    std::array<core::u8, 8>  entry_hash_prefix;      // 本条目计算得出的哈希前缀 (8B)
};
#pragma pack(pop)
static_assert(sizeof(AuditLogEntryPOD) == 64, "AuditLogEntryPOD must be exactly 64 bytes");
static_assert(alignof(AuditLogEntryPOD) == 64, "AuditLogEntryPOD must have 64-byte alignment");

template <core::usize kSectorCapacity = 64> // 默认 64 条记录组成 4096 字节存储块
struct alignas(4096) AuditSectorPOD {
    std::array<AuditLogEntryPOD, kSectorCapacity> entries;
};
static_assert(sizeof(AuditSectorPOD<64>) == 4096, "AuditSectorPOD must be exactly 4096 bytes");
static_assert(alignof(AuditSectorPOD<64>) == 4096, "AuditSectorPOD must have 4096-byte alignment");

class CryptographicAuditLedger {
public:
    CryptographicAuditLedger() noexcept 
        : current_seq_(0) {
        // Genesis 创世哈希锚点: H0 = SHA256("WORLDLOOM_GENESIS_AUDIT_ROOT_2026")
        auto genesis_digest = kernel::SHA256::Hash("WORLDLOOM_GENESIS_AUDIT_ROOT_2026");
        std::memcpy(last_hash_.data(), genesis_digest.bytes.data(), 16);
    }

    // 计算载荷摘要与记录前 56 字节摘要，更新本实例的序号及前序摘要。
    [[nodiscard]] AuditLogEntryPOD AppendAuditLog(
        AuditOpcode opcode,
        core::u64 actor_guid,
        core::u32 current_tick,
        std::span<const core::u8> payload_data
    ) noexcept {
        AuditLogEntryPOD entry{};
        entry.sequence_id = ++current_seq_;
        entry.timestamp_tick = current_tick;
        entry.action_opcode = static_cast<core::u16>(opcode);
        entry.actor_guid = actor_guid;
        entry.payload_bytes_len = static_cast<core::u16>(payload_data.size());

        // 1. 计算 Payload 哈希
        auto payload_full_sha = kernel::SHA256::Hash(payload_data);
        std::memcpy(entry.payload_sha_half.data(), payload_full_sha.bytes.data(), 16);

        // 2. 绑定前序哈希前缀
        entry.prev_entry_hash_prefix = last_hash_;

        // 3. 计算本条目哈希指纹 (哈希前 56 字节)
        auto entry_sha = kernel::SHA256::Hash(
            std::span<const core::u8>(reinterpret_cast<const core::u8*>(&entry), 56)
        );
        std::memcpy(entry.entry_hash_prefix.data(), entry_sha.bytes.data(), 8);
        std::memcpy(last_hash_.data(), entry_sha.bytes.data(), 16);

        return entry;
    }

    // 按创世锚、相邻序号和哈希前缀返回首个不匹配条目的位置。
    struct VerificationResult {
        bool valid = true;
        core::u64 corrupted_seq_id = 0;
        core::usize corrupted_index = 0;
        core::ErrorCode error_code = core::ErrorCode::SUCCESS;
    };

    [[nodiscard]] VerificationResult VerifyChainIntegrity(std::span<const AuditLogEntryPOD> chain) const noexcept {
        VerificationResult res;
        if (chain.empty()) return res;

        // 验证第一条记录的前序哈希是否为 Genesis 哈希
        auto genesis_digest = kernel::SHA256::Hash("WORLDLOOM_GENESIS_AUDIT_ROOT_2026");
        if (std::memcmp(chain[0].prev_entry_hash_prefix.data(), genesis_digest.bytes.data(), 16) != 0) {
            res.valid = false;
            res.corrupted_seq_id = chain[0].sequence_id;
            res.corrupted_index = 0;
            res.error_code = core::ErrorCode::ERR_AUDIT_HASH_CHAIN_MISMATCH;
            return res;
        }

        // 验证第一条记录自身的哈希指纹
        auto first_entry_sha = kernel::SHA256::Hash(
            std::span<const core::u8>(reinterpret_cast<const core::u8*>(&chain[0]), 56)
        );
        if (std::memcmp(chain[0].entry_hash_prefix.data(), first_entry_sha.bytes.data(), 8) != 0) {
            res.valid = false;
            res.corrupted_seq_id = chain[0].sequence_id;
            res.corrupted_index = 0;
            res.error_code = core::ErrorCode::ERR_AUDIT_HASH_CHAIN_MISMATCH;
            return res;
        }

        for (core::usize i = 1; i < chain.size(); ++i) {
            const auto& prev = chain[i - 1];
            const auto& curr = chain[i];

            // 1. 验证序号单调连续
            if (curr.sequence_id != prev.sequence_id + 1) {
                res.valid = false;
                res.corrupted_seq_id = curr.sequence_id;
                res.corrupted_index = i;
                res.error_code = core::ErrorCode::ERR_AUDIT_HASH_CHAIN_MISMATCH;
                return res;
            }

            // 2. 验证前序哈希指针一致性 (curr.prev_entry_hash_prefix 必须与 prev 的哈希前缀一致)
            auto prev_entry_sha = kernel::SHA256::Hash(
                std::span<const core::u8>(reinterpret_cast<const core::u8*>(&prev), 56)
            );
            if (std::memcmp(curr.prev_entry_hash_prefix.data(), prev_entry_sha.bytes.data(), 16) != 0) {
                res.valid = false;
                res.corrupted_seq_id = curr.sequence_id;
                res.corrupted_index = i;
                res.error_code = core::ErrorCode::ERR_AUDIT_HASH_CHAIN_MISMATCH;
                return res;
            }

            // 3. 验证当前记录自身的哈希指纹
            auto curr_entry_sha = kernel::SHA256::Hash(
                std::span<const core::u8>(reinterpret_cast<const core::u8*>(&curr), 56)
            );
            if (std::memcmp(curr.entry_hash_prefix.data(), curr_entry_sha.bytes.data(), 8) != 0) {
                res.valid = false;
                res.corrupted_seq_id = curr.sequence_id;
                res.corrupted_index = i;
                res.error_code = core::ErrorCode::ERR_AUDIT_HASH_CHAIN_MISMATCH;
                return res;
            }
        }

        return res;
    }

    [[nodiscard]] bool Restore(std::span<const AuditLogEntryPOD> chain) noexcept {
        if (!VerifyChainIntegrity(chain).valid) return false;
        if (chain.empty()) { Reset(); return true; }
        const auto& last = chain.back();
        const auto digest = kernel::SHA256::Hash(
            std::span<const core::u8>(reinterpret_cast<const core::u8*>(&last), 56));
        std::memcpy(last_hash_.data(), digest.bytes.data(), last_hash_.size());
        current_seq_ = last.sequence_id;
        return true;
    }

    [[nodiscard]] core::u64 GetCurrentSequence() const noexcept {
        return current_seq_;
    }

    void Reset() noexcept {
        current_seq_ = 0;
        auto genesis_digest = kernel::SHA256::Hash("WORLDLOOM_GENESIS_AUDIT_ROOT_2026");
        std::memcpy(last_hash_.data(), genesis_digest.bytes.data(), 16);
    }

private:
    core::u64 current_seq_;
    std::array<core::u8, 16> last_hash_{};
};

} // namespace worldloom::observability
