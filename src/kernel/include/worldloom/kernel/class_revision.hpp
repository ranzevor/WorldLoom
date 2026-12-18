#pragma once

#include "worldloom/core/types.hpp"
#include "worldloom/core/error_codes.hpp"
#include <span>
#include <array>
#include <string_view>
#include <cstring>
#include <cmath>
#include <functional>
#include <atomic>
#include <algorithm>

namespace worldloom::kernel {

// ============================================================================
// 1. SHA-256 密码学哈希算法实现 (NIST FIPS 180-4 标准, 零外部依赖, 零堆内存分配)
// ============================================================================
class SHA256 {
public:
    static constexpr core::usize kDigestSize = 32;

    struct Digest {
        std::array<core::u8, kDigestSize> bytes{};

        [[nodiscard]] bool operator==(const Digest& other) const noexcept {
            return std::memcmp(bytes.data(), other.bytes.data(), kDigestSize) == 0;
        }

        [[nodiscard]] bool operator!=(const Digest& other) const noexcept {
            return !(*this == other);
        }
    };

    SHA256() noexcept { Reset(); }

    void Reset() noexcept {
        state_[0] = 0x6a09e667u;
        state_[1] = 0xbb67ae85u;
        state_[2] = 0x3c6ef372u;
        state_[3] = 0xa54ff53au;
        state_[4] = 0x510e527fu;
        state_[5] = 0x9b05688cu;
        state_[6] = 0x1f83d9abu;
        state_[7] = 0x5be0cd19u;
        bit_count_ = 0;
        buffer_len_ = 0;
    }

    void Update(std::span<const core::u8> data) noexcept {
        for (core::u8 byte : data) {
            buffer_[buffer_len_++] = byte;
            if (buffer_len_ == 64) {
                Transform(buffer_.data());
                bit_count_ += 512;
                buffer_len_ = 0;
            }
        }
    }

    void Update(std::string_view str) noexcept {
        Update(std::span<const core::u8>(reinterpret_cast<const core::u8*>(str.data()), str.size()));
    }

    [[nodiscard]] Digest Finalize() noexcept {
        core::u64 total_bits = bit_count_ + buffer_len_ * 8;

        buffer_[buffer_len_++] = 0x80;
        if (buffer_len_ > 56) {
            while (buffer_len_ < 64) {
                buffer_[buffer_len_++] = 0x00;
            }
            Transform(buffer_.data());
            buffer_len_ = 0;
        }

        while (buffer_len_ < 56) {
            buffer_[buffer_len_++] = 0x00;
        }

        for (int i = 7; i >= 0; --i) {
            buffer_[buffer_len_++] = static_cast<core::u8>((total_bits >> (i * 8)) & 0xFFu);
        }

        Transform(buffer_.data());

        Digest digest;
        for (core::usize i = 0; i < 8; ++i) {
            digest.bytes[i * 4 + 0] = static_cast<core::u8>((state_[i] >> 24) & 0xFFu);
            digest.bytes[i * 4 + 1] = static_cast<core::u8>((state_[i] >> 16) & 0xFFu);
            digest.bytes[i * 4 + 2] = static_cast<core::u8>((state_[i] >> 8) & 0xFFu);
            digest.bytes[i * 4 + 3] = static_cast<core::u8>((state_[i] >> 0) & 0xFFu);
        }

        return digest;
    }

    [[nodiscard]] static Digest Hash(std::span<const core::u8> data) noexcept {
        SHA256 ctx;
        ctx.Update(data);
        return ctx.Finalize();
    }

    [[nodiscard]] static Digest Hash(std::string_view str) noexcept {
        SHA256 ctx;
        ctx.Update(str);
        return ctx.Finalize();
    }

private:
    static constexpr core::u32 kK[64] = {
        0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u, 0x3956c25bu, 0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u,
        0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u, 0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u,
        0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu, 0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
        0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u, 0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u,
        0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u, 0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u,
        0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u, 0xc76c51a3u, 0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
        0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u, 0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
        0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u, 0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u
    };

    [[nodiscard]] static constexpr core::u32 Rotr(core::u32 x, core::u32 n) noexcept {
        return (x >> n) | (x << (32 - n));
    }

    [[nodiscard]] static constexpr core::u32 Choose(core::u32 e, core::u32 f, core::u32 g) noexcept {
        return (e & f) ^ (~e & g);
    }

    [[nodiscard]] static constexpr core::u32 Majority(core::u32 a, core::u32 b, core::u32 c) noexcept {
        return (a & b) ^ (a & c) ^ (b & c);
    }

    [[nodiscard]] static constexpr core::u32 Sigma0(core::u32 x) noexcept {
        return Rotr(x, 2) ^ Rotr(x, 13) ^ Rotr(x, 22);
    }

    [[nodiscard]] static constexpr core::u32 Sigma1(core::u32 x) noexcept {
        return Rotr(x, 6) ^ Rotr(x, 11) ^ Rotr(x, 25);
    }

    [[nodiscard]] static constexpr core::u32 Gamma0(core::u32 x) noexcept {
        return Rotr(x, 7) ^ Rotr(x, 18) ^ (x >> 3);
    }

    [[nodiscard]] static constexpr core::u32 Gamma1(core::u32 x) noexcept {
        return Rotr(x, 17) ^ Rotr(x, 19) ^ (x >> 10);
    }

    void Transform(const core::u8* chunk) noexcept {
        core::u32 w[64];
        for (core::usize i = 0; i < 16; ++i) {
            w[i] = (static_cast<core::u32>(chunk[i * 4 + 0]) << 24) |\
                   (static_cast<core::u32>(chunk[i * 4 + 1]) << 16) |\
                   (static_cast<core::u32>(chunk[i * 4 + 2]) << 8)  |\
                   (static_cast<core::u32>(chunk[i * 4 + 3]) << 0);
        }
        for (core::usize i = 16; i < 64; ++i) {
            w[i] = Gamma1(w[i - 2]) + w[i - 7] + Gamma0(w[i - 15]) + w[i - 16];
        }

        core::u32 a = state_[0];
        core::u32 b = state_[1];
        core::u32 c = state_[2];
        core::u32 d = state_[3];
        core::u32 e = state_[4];
        core::u32 f = state_[5];
        core::u32 g = state_[6];
        core::u32 h = state_[7];

        for (core::usize i = 0; i < 64; ++i) {
            core::u32 t1 = h + Sigma1(e) + Choose(e, f, g) + kK[i] + w[i];
            core::u32 t2 = Sigma0(a) + Majority(a, b, c);
            h = g;
            g = f;
            f = e;
            e = d + t1;
            d = c;
            c = b;
            b = a;
            a = t1 + t2;
        }

        state_[0] += a;
        state_[1] += b;
        state_[2] += c;
        state_[3] += d;
        state_[4] += e;
        state_[5] += f;
        state_[6] += g;
        state_[7] += h;
    }

    core::u32 state_[8]{};
    core::u64 bit_count_{0};
    std::array<core::u8, 64> buffer_{};
    core::usize buffer_len_{0};
};

// ============================================================================
// 2. 256 位原型组件掩码位图 (ArchetypeMask: 32 Bytes)
// ============================================================================
struct ArchetypeMask {
    std::array<core::u64, 4> bits{0, 0, 0, 0};

    [[nodiscard]] constexpr bool TestBit(core::u32 component_id) const noexcept {
        if (component_id >= 256) return false;
        return (bits[component_id / 64] & (1ULL << (component_id % 64))) != 0;
    }

    constexpr void SetBit(core::u32 component_id) noexcept {
        if (component_id < 256) {
            bits[component_id / 64] |= (1ULL << (component_id % 64));
        }
    }

    constexpr void ClearBit(core::u32 component_id) noexcept {
        if (component_id < 256) {
            bits[component_id / 64] &= ~(1ULL << (component_id % 64));
        }
    }

    [[nodiscard]] constexpr bool HasAll(const ArchetypeMask& required) const noexcept {
        return ((bits[0] & required.bits[0]) == required.bits[0]) &&
               ((bits[1] & required.bits[1]) == required.bits[1]) &&
               ((bits[2] & required.bits[2]) == required.bits[2]) &&
               ((bits[3] & required.bits[3]) == required.bits[3]);
    }

    [[nodiscard]] constexpr bool HasAny(const ArchetypeMask& other) const noexcept {
        return ((bits[0] & other.bits[0]) != 0) ||
               ((bits[1] & other.bits[1]) != 0) ||
               ((bits[2] & other.bits[2]) != 0) ||
               ((bits[3] & other.bits[3]) != 0);
    }

    [[nodiscard]] constexpr bool IsEmpty() const noexcept {
        return bits[0] == 0 && bits[1] == 0 && bits[2] == 0 && bits[3] == 0;
    }

    [[nodiscard]] constexpr bool operator==(const ArchetypeMask& other) const noexcept {
        return bits[0] == other.bits[0] && bits[1] == other.bits[1] &&
               bits[2] == other.bits[2] && bits[3] == other.bits[3];
    }

    [[nodiscard]] constexpr bool operator!=(const ArchetypeMask& other) const noexcept {
        return !(*this == other);
    }

    constexpr ArchetypeMask operator|(const ArchetypeMask& other) const noexcept {
        return ArchetypeMask{
            .bits = {
                bits[0] | other.bits[0],
                bits[1] | other.bits[1],
                bits[2] | other.bits[2],
                bits[3] | other.bits[3]
            }
        };
    }

    constexpr ArchetypeMask operator&(const ArchetypeMask& other) const noexcept {
        return ArchetypeMask{
            .bits = {
                bits[0] & other.bits[0],
                bits[1] & other.bits[1],
                bits[2] & other.bits[2],
                bits[3] & other.bits[3]
            }
        };
    }
};

// ============================================================================
// 3. 不可变类版本快照结构体 (ClassRevisionPOD: 192 Bytes, 64B 对齐)
// ============================================================================
#pragma pack(push, 1)
struct alignas(64) ClassRevisionPOD {
    std::array<core::u8, 32> revision_hash;         // 规范内容 SHA-256 内容寻址哈希 (32B)
    core::u32                class_id;              // 类的全局逻辑 ID (4B)
    core::u16                parent_count;          // 直接父类数量 (最大 8) (2B)
    core::u16                trait_count;           // 混入 Trait 数量 (最大 8) (2B)
    core::u16                mro_count;             // C3 线性化后继承链总长度 (最大 16) (2B)
    core::u16                flags;                 // 标志位 (0x01: ABSTRACT, 0x02: FINAL, 0x04: NATIVE) (2B)
    core::u32                alignment_pad;         // 对齐填充使 ArchetypeMask 8字节对齐 (4B)
    ArchetypeMask            component_mask;        // 该类挂载的组件原型 256 位掩码 (32B)
    std::array<core::u32, 8> direct_parents;        // 直接父类 class_id 列表 (32B)
    std::array<core::u32, 16> mro_sequence;         // C3 线性化求解得出的方法解析顺序列表 (64B)
    core::u64                created_tick;          // 注册时的全局世界 Tick 时间戳 (8B)
    std::array<core::u8, 8>  reserved_padding;      // 严格填充补齐至 192 字节 (8B)
};
#pragma pack(pop)

static_assert(sizeof(ClassRevisionPOD) == 192, "ClassRevisionPOD must be exactly 192 bytes (3 cache lines)");
static_assert(alignof(ClassRevisionPOD) == 64, "ClassRevisionPOD must have 64-byte alignment");

// ============================================================================
// 4. C3 超类线性化 (C3 Linearization) 算法形式化实现 (零堆内存分配)
// ============================================================================
struct MROResult {
    std::array<core::u32, 16> sequence{};
    core::u32 count = 0;
    bool success = false;
    core::ErrorCode error_code = core::ErrorCode::SUCCESS;
};

template <typename ParentMROLookupFn>
[[nodiscard]] MROResult ComputeC3Linearization(
    core::u32 target_class_id,
    std::span<const core::u32> direct_parents,
    ParentMROLookupFn&& get_parent_mro_fn
) noexcept {
    MROResult result;
    result.sequence[result.count++] = target_class_id;

    if (direct_parents.empty()) {
        result.success = true;
        return result;
    }

    if (direct_parents.size() > 8) {
        result.success = false;
        result.error_code = core::ErrorCode::ERR_MRO_INCONSISTENT_HIERARCHY;
        return result;
    }

    for (core::usize i = 0; i < direct_parents.size(); ++i) {
        if (direct_parents[i] == target_class_id) {
            result.success = false;
            result.error_code = core::ErrorCode::ERR_MRO_CYCLIC_INHERITANCE;
            return result;
        }
        if (std::find(direct_parents.begin(), direct_parents.begin() + i, direct_parents[i]) !=
            direct_parents.begin() + i) {
            result.error_code = core::ErrorCode::ERR_MRO_INCONSISTENT_HIERARCHY;
            return result;
        }
    }

    // 静态工作列表 (最多支持 8 个直接父类 MRO 列表 + 1 个直接父类顺序约束列表)
    struct WorkingList {
        std::array<core::u32, 16> elements{};
        core::u32 head_idx = 0;
        core::u32 total = 0;

        [[nodiscard]] bool Empty() const noexcept { return head_idx >= total; }
        [[nodiscard]] core::u32 Head() const noexcept { return elements[head_idx]; }
    };

    std::array<WorkingList, 10> lists{};
    core::u32 list_count = 0;

    // 1. 填充父类的已计算 MRO 序列
    for (core::u32 p_id : direct_parents) {
        std::span<const core::u32> p_mro;
        try {
            p_mro = get_parent_mro_fn(p_id);
        } catch (...) {
            result.error_code = core::ErrorCode::ERR_MRO_INCONSISTENT_HIERARCHY;
            return result;
        }
        if (p_mro.empty() || p_mro.size() > 16 || p_mro.front() != p_id) {
            result.success = false;
            result.error_code = core::ErrorCode::ERR_MRO_INCONSISTENT_HIERARCHY;
            return result;
        }

        for (core::usize i = 0; i < p_mro.size(); ++i) {
            if (p_mro[i] == target_class_id) {
                result.error_code = core::ErrorCode::ERR_MRO_CYCLIC_INHERITANCE;
                return result;
            }
            if (std::find(p_mro.begin(), p_mro.begin() + i, p_mro[i]) != p_mro.begin() + i) {
                result.error_code = core::ErrorCode::ERR_MRO_INCONSISTENT_HIERARCHY;
                return result;
            }
            lists[list_count].elements[i] = p_mro[i];
        }
        lists[list_count].head_idx = 0;
        lists[list_count].total = static_cast<core::u32>(p_mro.size());
        list_count++;
    }

    // 2. 追加直接父类序列作为约束列表
    for (core::usize i = 0; i < direct_parents.size(); ++i) {
        lists[list_count].elements[i] = direct_parents[i];
    }
    lists[list_count].head_idx = 0;
    lists[list_count].total = static_cast<core::u32>(direct_parents.size());
    list_count++;

    // 3. 执行 Merge 核心循环
    while (true) {
        bool all_empty = true;
        for (core::u32 i = 0; i < list_count; ++i) {
            if (!lists[i].Empty()) {
                all_empty = false;
                break;
            }
        }
        if (all_empty) break;

        core::u32 selected_candidate = 0;
        bool candidate_found = false;

        for (core::u32 i = 0; i < list_count; ++i) {
            if (lists[i].Empty()) continue;
            core::u32 cand = lists[i].Head();

            // 检查 cand 是否存在于任何其他列表的 tail (即从 head_idx + 1 开始的后续部分)
            bool in_any_tail = false;
            for (core::u32 j = 0; j < list_count; ++j) {
                if (lists[j].Empty()) continue;
                for (core::u32 k = lists[j].head_idx + 1; k < lists[j].total; ++k) {
                    if (lists[j].elements[k] == cand) {
                        in_any_tail = true;
                        break;
                    }
                }
                if (in_any_tail) break;
            }

            if (!in_any_tail) {
                selected_candidate = cand;
                candidate_found = true;
                break;
            }
        }

        if (!candidate_found) {
            // Merge 冲突: 存在环形依赖或无法线性化
            result.success = false;
            result.error_code = core::ErrorCode::ERR_MRO_INCONSISTENT_HIERARCHY;
            return result;
        }

        if (result.count < 16) {
            result.sequence[result.count++] = selected_candidate;
        } else {
            result.success = false;
            result.error_code = core::ErrorCode::ERR_MRO_INCONSISTENT_HIERARCHY;
            return result;
        }

        // 从所有列表的头部剔除 selected_candidate
        for (core::u32 i = 0; i < list_count; ++i) {
            if (!lists[i].Empty() && lists[i].Head() == selected_candidate) {
                lists[i].head_idx++;
            }
        }
    }

    result.success = true;
    result.error_code = core::ErrorCode::SUCCESS;
    return result;
}

// ============================================================================
// 5. 字段约束收紧法则 (Constraint Subtyping Validation)
// ============================================================================
struct NumericConstraintDomain {
    core::f32 min_val;
    core::f32 max_val;

    [[nodiscard]] constexpr bool IsValid() const noexcept {
        return min_val <= max_val;
    }

    // 子类区间必须严格收紧在父类区间内: Domain_child ⊆ Domain_parent
    [[nodiscard]] constexpr bool IsSubtypeTightened(const NumericConstraintDomain& parent_domain) const noexcept {
        return (min_val >= parent_domain.min_val) && (max_val <= parent_domain.max_val);
    }
};

struct EnumConstraintDomain {
    core::u64 allowed_mask; // 64 种枚举值的位掩码

    // 子类枚举集合必须为父类枚举集合的严格子集: Mask_child ⊆ Mask_parent
    [[nodiscard]] constexpr bool IsSubtypeTightened(const EnumConstraintDomain& parent_domain) const noexcept {
        return (allowed_mask & ~parent_domain.allowed_mask) == 0;
    }
};

// ============================================================================
// 6. 不可变类版本全局注册表 (ClassRevisionRegistry: 4,096 容量, O(1) 哈希索引, 64B 对齐)
// ============================================================================
template <core::u32 kMaxClasses = 4096>
class alignas(64) ClassRevisionRegistry {
public:
    static_assert(kMaxClasses > 0 && kMaxClasses <= 0x7fffffffu, "Class capacity must be nonzero and bounded");
    static constexpr core::u32 kHashIndexCapacity = kMaxClasses * 2; // 8192 slots
    static constexpr core::u32 kHashIndexMask = kHashIndexCapacity - 1;

    ClassRevisionRegistry() noexcept {
        Clear();
    }

    // 注册不可变类快照 (单写多读, O(1) 追加与哈希索引挂载)
    [[nodiscard]] core::ErrorCode RegisterRevision(const ClassRevisionPOD& rev) noexcept {
        if (rev.parent_count > rev.direct_parents.size() || rev.trait_count > 8 ||
            rev.mro_count > rev.mro_sequence.size()) {
            return core::ErrorCode::ERR_COMPILER_SCHEMA_VALIDATION_FAIL;
        }
        if (const auto* existing = FindByHash(rev.revision_hash)) {
            if (!SameRevisionMetadata(*existing, rev)) {
                return core::ErrorCode::ERR_CLASS_REVISION_CONTENT_CONFLICT;
            }
            return core::ErrorCode::SUCCESS;
        }

        core::u32 curr = count_.load(std::memory_order_relaxed);
        if (curr >= kMaxClasses) {
            return core::ErrorCode::ERR_COMPILER_SCHEMA_VALIDATION_FAIL;
        }

        revisions_[curr] = rev;

        // 插入哈希索引 (线性探测开放寻址)
        core::u32 slot = HashToSlot(rev.revision_hash);
        while (hash_slots_[slot].load(std::memory_order_relaxed) != 0xFFFFFFFFu) {
            slot = (slot + 1) % kHashIndexCapacity;
        }
        hash_slots_[slot].store(curr, std::memory_order_release);

        // 记录最新 class_id 索引
        if (rev.class_id < kMaxClasses) {
            class_id_latest_idx_[rev.class_id].store(curr, std::memory_order_release);
        }

        count_.store(curr + 1, std::memory_order_release);
        return core::ErrorCode::SUCCESS;
    }

    // 按 32 字节内容标识查找不可变类定义；平均 O(1)，冲突时有界探测。
    [[nodiscard]] const ClassRevisionPOD* FindByHash(std::span<const core::u8, 32> hash) const noexcept {
        const core::u32 visible_count = count_.load(std::memory_order_acquire);
        core::u32 slot = HashToSlot(hash);
        for (core::u32 i = 0; i < kHashIndexCapacity; ++i) {
            core::u32 rev_idx = hash_slots_[slot].load(std::memory_order_acquire);
            if (rev_idx == 0xFFFFFFFFu) {
                return nullptr; // 未找到
            }
            if (rev_idx < visible_count &&
                std::memcmp(revisions_[rev_idx].revision_hash.data(), hash.data(), 32) == 0) {
                return &revisions_[rev_idx];
            }
            slot = (slot + 1) % kHashIndexCapacity;
        }
        return nullptr;
    }

    // 按 class_id 查找最新版本；范围外使用有界倒序查找。
    [[nodiscard]] const ClassRevisionPOD* FindLatestByClassId(core::u32 class_id) const noexcept {
        return FindLatestByClassId(class_id, GetCount());
    }

    // published_count 由 GetCount 捕获；读取期间允许追加，Clear 要求无并发读写者。
    [[nodiscard]] const ClassRevisionPOD* FindLatestByClassId(
        core::u32 class_id, core::u32 published_count) const noexcept {
        const core::u32 visible_count = std::min(published_count, GetCount());
        if (class_id < kMaxClasses) {
            const core::u32 idx = class_id_latest_idx_[class_id].load(std::memory_order_acquire);
            if (idx == 0xFFFFFFFFu) {
                return nullptr;
            }
            if (idx < visible_count) {
                return &revisions_[idx];
            }
        }
        for (core::u32 i = visible_count; i > 0; --i) {
            if (revisions_[i - 1].class_id == class_id) {
                return &revisions_[i - 1];
            }
        }
        return nullptr;
    }

    // 兼容别名
    [[nodiscard]] const ClassRevisionPOD* FindByClassId(core::u32 class_id) const noexcept {
        return FindLatestByClassId(class_id);
    }

    // 获取当前注册类版本总数
    [[nodiscard]] core::u32 GetCount() const noexcept {
        return count_.load(std::memory_order_acquire);
    }

    void Clear() noexcept {
        count_.store(0, std::memory_order_release);
        for (auto& s : hash_slots_) {
            s.store(0xFFFFFFFFu, std::memory_order_relaxed);
        }
        for (auto& c : class_id_latest_idx_) {
            c.store(0xFFFFFFFFu, std::memory_order_relaxed);
        }
    }

private:
    [[nodiscard]] static bool SameRevisionMetadata(
        const ClassRevisionPOD& left, const ClassRevisionPOD& right) noexcept {
        return left.class_id == right.class_id && left.parent_count == right.parent_count &&
               left.trait_count == right.trait_count && left.mro_count == right.mro_count &&
               left.flags == right.flags && left.component_mask == right.component_mask &&
               std::equal(left.direct_parents.begin(), left.direct_parents.begin() + left.parent_count,
                          right.direct_parents.begin()) &&
               std::equal(left.mro_sequence.begin(), left.mro_sequence.begin() + left.mro_count,
                          right.mro_sequence.begin());
    }

    [[nodiscard]] static core::u32 HashToSlot(std::span<const core::u8, 32> hash) noexcept {
        core::u64 prefix = (static_cast<core::u64>(hash[0]) << 56) |
                           (static_cast<core::u64>(hash[1]) << 48) |
                           (static_cast<core::u64>(hash[2]) << 40) |
                           (static_cast<core::u64>(hash[3]) << 32) |
                           (static_cast<core::u64>(hash[4]) << 24) |
                           (static_cast<core::u64>(hash[5]) << 16) |
                           (static_cast<core::u64>(hash[6]) << 8)  |
                           (static_cast<core::u64>(hash[7]) << 0);
        return static_cast<core::u32>((prefix ^ (prefix >> 32)) % kHashIndexCapacity);
    }

    std::array<ClassRevisionPOD, kMaxClasses> revisions_{};
    alignas(64) std::array<std::atomic<core::u32>, kHashIndexCapacity> hash_slots_{};
    alignas(64) std::array<std::atomic<core::u32>, kMaxClasses> class_id_latest_idx_{};
    alignas(64) std::atomic<core::u32> count_{0};
};

} // namespace worldloom::kernel
