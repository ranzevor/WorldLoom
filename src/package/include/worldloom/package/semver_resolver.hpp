#pragma once

#include <worldloom/core/types.hpp>
#include <worldloom/core/error_codes.hpp>

#include <array>
#include <cstdint>
#include <cstring>
#include <span>
#include <string_view>
#include <algorithm>

namespace worldloom::package {

using namespace worldloom::core;

#pragma pack(push, 1)

// SemVer 2.0.0 语义版本结构体 (12 Bytes) (LLD-M02 §3.1)
struct SemVerVersionPOD {
    uint32_t major{0};                   // 主版本号 (4B)
    uint32_t minor{0};                   // 次版本号 (4B)
    uint32_t patch{0};                   // 修订版本号 (4B)

    [[nodiscard]] constexpr bool operator<(const SemVerVersionPOD& o) const noexcept {
        if (major != o.major) return major < o.major;
        if (minor != o.minor) return minor < o.minor;
        return patch < o.patch;
    }

    [[nodiscard]] constexpr bool operator==(const SemVerVersionPOD& o) const noexcept {
        return major == o.major && minor == o.minor && patch == o.patch;
    }

    [[nodiscard]] constexpr bool operator!=(const SemVerVersionPOD& o) const noexcept {
        return !(*this == o);
    }

    [[nodiscard]] constexpr bool operator<=(const SemVerVersionPOD& o) const noexcept {
        return *this < o || *this == o;
    }

    [[nodiscard]] constexpr bool operator>(const SemVerVersionPOD& o) const noexcept {
        return !(*this <= o);
    }

    [[nodiscard]] constexpr bool operator>=(const SemVerVersionPOD& o) const noexcept {
        return !(*this < o);
    }
};
static_assert(sizeof(SemVerVersionPOD) == 12, "SemVerVersionPOD must be exactly 12 bytes");
static_assert(TriviallyCopyablePOD<SemVerVersionPOD>, "SemVerVersionPOD must be POD");

// 语义化版本约束操作符 (LLD-M02 §1.1, §3.1)
enum class ConstraintOp : uint8_t {
    OP_EXACT = 0x01, // = (精确匹配)
    OP_GTE   = 0x02, // >= (大于等于)
    OP_CARET = 0x03, // ^ (Caret 兼容: 允许同主版本的向上兼容)
    OP_TILDE = 0x04  // ~ (Tilde 兼容: 允许同次版本的补丁更新)
};

// 单条 Mod 依赖边声明结构体 (20 Bytes) (LLD-M02 §3.1)
struct ModDependencyEdgePOD {
    uint32_t         target_mod_id{0};   // 被依赖的目标 Mod 唯一 ID (4B)
    ConstraintOp     constraint_op{ConstraintOp::OP_EXACT}; // 约束操作符 (1B)
    uint8_t          reserved_pad[3]{0, 0, 0}; // 对齐填充 (3B)
    SemVerVersionPOD target_version{};   // 声明的目标版本基准 (12B)
};
static_assert(sizeof(ModDependencyEdgePOD) == 20, "ModDependencyEdgePOD must be exactly 20 bytes");
static_assert(TriviallyCopyablePOD<ModDependencyEdgePOD>, "ModDependencyEdgePOD must be POD");

// 紧凑 Mod 清单描述节点 (严格 Cache-Line 64B 对齐，256 Bytes) (LLD-M02 §3.1)
struct alignas(64) ModManifestNodePOD {
    uint32_t            mod_id{0};           // 本 Mod 唯一 ID (4B)
    SemVerVersionPOD    version{};           // 本 Mod 语义版本 (12B)
    uint16_t            dependency_count{0}; // 依赖项数量 (最大 8) (2B)
    uint16_t            load_priority{0};    // 显式加载优先级 (2B)
    std::array<ModDependencyEdgePOD, 8> dependencies{}; // 8 项固定依赖槽位 (160B)
    uint8_t             reserved_padding[76]{0}; // 严格对齐补齐至 256 字节 (76B)
};
#pragma pack(pop)

static_assert(sizeof(ModManifestNodePOD) == 256, "ModManifestNodePOD must be exactly 256 bytes");
static_assert(alignof(ModManifestNodePOD) == 64, "ModManifestNodePOD must have 64-byte alignment");
static_assert(TriviallyCopyablePOD<ModManifestNodePOD>, "ModManifestNodePOD must be POD");

// SemVer 依赖图求解器与 Kahn 拓扑排序器 (LLD-M02 §1, §4)
template <size_t kMaxMods = 256>
class alignas(64) SemVerDependencyResolver {
public:
    SemVerDependencyResolver() noexcept : node_count_(0), last_error_(ErrorCode::SUCCESS) {}

    // 添加 Mod 清单节点 (零堆内存分配)
    [[nodiscard]] bool AddModManifest(const ModManifestNodePOD& node) noexcept {
        if (node_count_ >= kMaxMods) [[unlikely]] {
            last_error_ = ErrorCode::ERR_VFS_MOUNT_STACK_OVERFLOW;
            return false;
        }
        if (node.dependency_count > node.dependencies.size()) {
            last_error_ = ErrorCode::ERR_MOD_DEPENDENCY_MISSING; return false;
        }
        for (size_t i = 0; i < node_count_; ++i) if (nodes_[i].mod_id == node.mod_id) {
            last_error_ = ErrorCode::ERR_ROUTER_PRIORITY_CONFLICT; return false;
        }
        for (size_t i = 0; i < node.dependency_count; ++i)
            for (size_t j = 0; j < i; ++j) if (node.dependencies[i].target_mod_id == node.dependencies[j].target_mod_id) {
                last_error_ = ErrorCode::ERR_ROUTER_PRIORITY_CONFLICT; return false;
            }
        nodes_[node_count_++] = node;
        last_error_ = ErrorCode::SUCCESS;
        return true;
    }

    void Clear() noexcept {
        node_count_ = 0;
        last_error_ = ErrorCode::SUCCESS;
    }

    [[nodiscard]] size_t Count() const noexcept { return node_count_; }
    [[nodiscard]] ErrorCode GetLastErrorCode() const noexcept { return last_error_; }

    // 检查 SemVer 2.0.0 版本约束谓词 (LLD-M02 §1.1)
    [[nodiscard]] static constexpr bool CheckVersionConstraint(
        const SemVerVersionPOD& actual,
        ConstraintOp op,
        const SemVerVersionPOD& required
    ) noexcept {
        switch (op) {
            case ConstraintOp::OP_EXACT:
                return actual == required;

            case ConstraintOp::OP_GTE:
                return actual >= required;

            case ConstraintOp::OP_CARET: {
                // ^ 约束规则:
                // 若 actual < required，直接不满足
                if (actual < required) return false;
                // 若 Major > 0: 必须处于 [M.m.p, (M+1).0.0) 之间，即 actual.major == required.major
                if (required.major > 0) {
                    return actual.major == required.major;
                }
                // 若 Major == 0 且 Minor > 0: 必须处于 [0.m.p, 0.(m+1).0) 之间
                if (required.minor > 0) {
                    return actual.major == 0 && actual.minor == required.minor;
                }
                // 若 Major == 0 且 Minor == 0: 必须精确相等 [0.0.p, 0.0.p]
                return actual == required;
            }

            case ConstraintOp::OP_TILDE: {
                // ~ 约束规则:
                // 若 actual < required，直接不满足
                if (actual < required) return false;
                // 允许补丁级别更新: 必须处于 [M.m.p, M.(m+1).0) 之间
                return actual.major == required.major && actual.minor == required.minor;
            }

            default:
                return false;
        }
    }

    // 执行 Kahn 拓扑排序与版本约束闭包求解 (LLD-M02 §2, §4)
    [[nodiscard]] bool ResolveLoadOrder(
        std::array<uint32_t, kMaxMods>& out_load_order,
        size_t& out_order_count
    ) noexcept {
        out_order_count = 0;
        last_error_ = ErrorCode::SUCCESS;

        if (node_count_ == 0) return true;

        std::array<uint16_t, kMaxMods> in_degree{};
        // 邻接矩阵: adj_matrix[u][v] = 1 表示 v 依赖 u (即 u 必须先于 v 加载)
        std::array<std::array<uint8_t, kMaxMods>, kMaxMods> adj_matrix{};

        for (size_t i = 0; i < node_count_; ++i) {
            in_degree[i] = 0;
            for (size_t j = 0; j < node_count_; ++j) {
                adj_matrix[i][j] = 0;
            }
        }

        // 1. 构建依赖图并严格校验版本约束
        for (size_t i = 0; i < node_count_; ++i) {
            const auto& node = nodes_[i];
            for (size_t d = 0; d < node.dependency_count; ++d) {
                const auto& dep = node.dependencies[d];
                
                // 查找目标被依赖 Mod
                int32_t target_idx = -1;
                for (size_t j = 0; j < node_count_; ++j) {
                    if (nodes_[j].mod_id == dep.target_mod_id) {
                        target_idx = static_cast<int32_t>(j);
                        break;
                    }
                }

                if (target_idx == -1) [[unlikely]] {
                    last_error_ = ErrorCode::ERR_MOD_DEPENDENCY_MISSING;
                    return false; // 依赖缺失
                }

                // 校验版本约束是否满足
                if (!CheckVersionConstraint(nodes_[target_idx].version, dep.constraint_op, dep.target_version)) [[unlikely]] {
                    last_error_ = ErrorCode::ERR_SEMVER_UNRESOLVABLE_CONSTRAINT;
                    return false; // 版本不满足约束
                }

                // 添加有向边: target_idx -> i
                if (adj_matrix[target_idx][i] == 0) {
                    adj_matrix[target_idx][i] = 1;
                    in_degree[i]++;
                }
            }
        }

        // 2. 将所有入度为 0 的节点加入就绪队列
        std::array<uint16_t, kMaxMods> ready_queue{};
        size_t q_head = 0;
        size_t q_tail = 0;

        for (size_t i = 0; i < node_count_; ++i) {
            if (in_degree[i] == 0) {
                ready_queue[q_tail++] = static_cast<uint16_t>(i);
            }
        }

        // 3. 执行 Kahn 拓扑排序迭代
        while (q_head < q_tail) {
            // 可选: 对当前就绪节点按优先级降序进行微调
            uint16_t u = ready_queue[q_head++];
            out_load_order[out_order_count++] = nodes_[u].mod_id;

            for (size_t v = 0; v < node_count_; ++v) {
                if (adj_matrix[u][v] == 1) {
                    if (--in_degree[v] == 0) {
                        ready_queue[q_tail++] = static_cast<uint16_t>(v);
                    }
                }
            }
        }

        // 4. 循环依赖闭环死锁判定 (LLD-M02 §2)
        if (out_order_count < node_count_) [[unlikely]] {
            last_error_ = ErrorCode::ERR_SEMVER_CYCLIC_DEPENDENCY;
            return false;
        }

        return true;
    }

private:
    std::array<ModManifestNodePOD, kMaxMods> nodes_;
    size_t node_count_;
    ErrorCode last_error_;
};

} // namespace worldloom::package
