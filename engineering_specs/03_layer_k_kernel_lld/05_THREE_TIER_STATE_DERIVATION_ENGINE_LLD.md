# [WorldLoom-SPEC-LLD-K05] Layer-K 三层状态直和推导引擎详细设计说明书 (Three-Tier State Derivation Engine - Low-Level Design)

> **文档唯一编号**：`WorldLoom-SPEC-LLD-K05`  
> **文档修订**：`v1.0.0`  
> **WorldLoom 设计依据**：`docs/design/03-kernel-world-algebra.md`, `docs/design/04-world-class-evolution.md`, `docs/design/20-world-meta-model.md`  
> **工程依赖**：`[Ref: WorldLoom-SPEC-REQ-001 §3 FR-K06]`, `[Ref: WorldLoom-SPEC-REQ-003 §2]`, `[Ref: WorldLoom-SPEC-REQ-008 §2.1]`, `[Ref: WorldLoom-SPEC-ARCH-001 §1, §5]`, `[Ref: WorldLoom-SPEC-LLD-K04 §1~§3]`  

---

## 1. 三层状态直和代数模型形式化推导 (Three-Tier Direct-Sum Algebra Formalism)

### 1.1 实体状态三层分解体系 (Three-Tier State Decomposition)
在 WorldLoom 引擎内核中，为了保证百万级实体在 60Hz 权威循环下的极低内存占用与高并发演化，任意实体 $e$ 的瞬时物理状态 $State(e)$ 不做全量扁平存储，而是形式化为三层代数直和结构：

```
[ Tier 1: 不可变基类快照 Base Class Schema ] ── (全局共享静态只读, 零实体额外开销)
                      │
                      ▼ ⊕ (C3 MRO 拓扑直和)
[ Tier 2: 混入 Trait 默认值集合 Trait Defaults ] ─ (全局共享不可变, 覆盖基类默认值)
                      │
                      ▼ ⊕ (脏位图动态叠加)
[ Tier 3: 实体局部差分 LocalDelta ] ────────── (实体独占 64B 紧凑内存, 覆盖运行时修改字段)
                      │
                      ▼
            [ 瞬时物理权威状态 State(e) ]
```

### 1.2 形式化状态计算方程 (State Derivation Formalism)
对于实体 $e$，其挂载组件 $C_k$ 中字段 $f$ 的最终计算值 $Val(e, C_k, f)$ 严格遵循偏序优先级直和规则：

$$State(e) = \left( ClassRevision(e) \oplus \bigoplus_{t \in Traits(e)} TraitDefaults(t) \right) \oplus LocalDelta(e)$$

- **字段级优先级掩码公理（Precedence Invariant）**：
  $$Val(e, C_k, f) = \begin{cases} 
  LocalDelta(e, C_k, f), & \text{if } DirtyBit(e, C_k, f) = 1 \\
  TraitDefaults(t_m, C_k, f), & \text{else if } \exists t_m \in Traits(e) \text{ providing } f \text{ (highest MRO)} \\
  ClassRevision(e, C_k, f), & \text{otherwise}
  \end{cases}$$

---

## 2. 局部差分 `LocalDelta` 内存布局与脏位图 (LocalDelta Memory Layout & Dirty Bitset)

### 2.1 紧凑结构体定义 (LocalDeltaPOD: 64 Bytes)

```cpp
#pragma pack(push, 1)
struct alignas(64) LocalDeltaPOD {
    EntityHandle entity_handle;          // 关联实体代数句柄 (8B)
    uint64_t     dirty_mask_lo;          // 字段脏位图低 64 位 (字段 0 ~ 63) (8B)
    uint64_t     dirty_mask_hi;          // 字段脏位图高 64 位 (字段 64 ~ 127) (8B)
    uint16_t     override_count;         // 发生覆盖的字段总数 (2B)
    uint16_t     flags;                  // 差分标志位 (2B)
    uint32_t     last_mutated_rev;       // 最近一次局部修改的世界版本号 (4B)
    std::array<uint8_t, 32> inline_data; // 32 字节紧凑内联局部数值缓冲区 (32B)
};
#pragma pack(pop)
static_assert(sizeof(LocalDeltaPOD) == 64, "LocalDeltaPOD must be exactly 64 bytes");
static_assert(alignof(LocalDeltaPOD) == 64, "LocalDeltaPOD must align to 64 bytes");
```

### 2.2 脏位图寻址与读写算子 (Dirty Bitset Operations)

```cpp
class LocalDeltaAccessor {
public:
    [[nodiscard]] static constexpr bool IsDirty(const LocalDeltaPOD& delta, uint16_t field_id) noexcept {
        if (field_id < 64) {
            return (delta.dirty_mask_lo & (1ULL << field_id)) != 0;
        } else if (field_id < 128) {
            return (delta.dirty_mask_hi & (1ULL << (field_id - 64))) != 0;
        }
        return false;
    }

    static void SetDirty(LocalDeltaPOD& delta, uint16_t field_id, bool dirty) noexcept {
        if (field_id < 64) {
            if (dirty) delta.dirty_mask_lo |= (1ULL << field_id);
            else       delta.dirty_mask_lo &= ~(1ULL << field_id);
        } else if (field_id < 128) {
            if (dirty) delta.dirty_mask_hi |= (1ULL << (field_id - 64));
            else       delta.dirty_mask_hi &= ~(1ULL << (field_id - 64));
        }
    }
};
```

---

## 3. 直和推导算子算法伪代码与零堆内存计算 (Direct-Sum Derivation Algorithm)

### 3.1 零堆分配状态推导实现 (Zero-Heap State Derivation Algorithm)

```cpp
template <typename TComponent>
[[nodiscard]] TComponent DeriveComponentState(
    EntityHandle handle,
    const ClassRevisionPOD& class_rev,
    const std::span<const TraitDefPOD> traits,
    const LocalDeltaPOD* local_delta
) noexcept {
    static_assert(std::is_trivially_copyable_v<TComponent>, "Component must be POD");
    TComponent derived{};

    // 1. 装载 Tier 1: 基类快照默认值 (从 ClassRevision 静态切片拷贝)
    std::memcpy(&derived, class_rev.GetComponentDefaultBytes<TComponent>(), sizeof(TComponent));

    // 2. 叠加 Tier 2: 遍历 Trait 列表按 MRO 顺序进行覆盖 (若有)
    for (const auto& trait : traits) {
        if (trait.HasComponentOverride<TComponent>()) {
            const auto* trait_bytes = trait.GetComponentOverrideBytes<TComponent>();
            const auto& trait_mask = trait.GetOverrideFieldMask<TComponent>();
            
            // 按字段位掩码局部覆盖
            ApplyFieldMaskCopy(&derived, trait_bytes, trait_mask, sizeof(TComponent));
        }
    }

    // 3. 叠加 Tier 3: 局部差分覆盖 (如果存在且脏位有效)
    if (local_delta != nullptr && (local_delta->dirty_mask_lo != 0 || local_delta->dirty_mask_hi != 0)) {
        for (uint16_t f_id = 0; f_id < sizeof(TComponent); ++f_id) {
            if (LocalDeltaAccessor::IsDirty(*local_delta, f_id)) {
                auto* dst_bytes = reinterpret_cast<uint8_t*>(&derived);
                dst_bytes[f_id] = local_delta->inline_data[f_id % 32];
            }
        }
    }

    return derived;
}
```

---

## 4. 差分压实与自愈重置算子 (Delta Compaction & Garbage Collection)

- **差分压实法则（Compaction Invariant）**：  
  在状态回写或长周期检查时，若 `LocalDelta` 中的字段值经过物理模拟或状态回滚后，恢复与 `BaseClass ⊕ Traits` 计算的默认值完全一致：
  1. 自动清除对应的脏位图掩码位：`SetDirty(delta, field_id, false)`；
  2. 当 `dirty_mask_lo == 0 && dirty_mask_hi == 0` 时，释放该实体的独占 `LocalDelta` 槽位，将其回退为**纯衍生只读实体（Purely Derived Entity）**，实现极致内存自愈回收。

---

## 5. 错误矩阵、安全断言与边界守卫 (Error Matrix & Safety Bounds)

| 错误代码 (Spec 28) | 触发判定条件 | 发生子系统/算子 | 严重级别 | 系统降级与自愈策略 |
|---|---|---|---|---|
| `ERR_DELTA_FIELD_OUT_OF_BOUNDS` | 局部差分访问字段 `field_id >= 128` | Layer-K / Derivation | P1 (High) | 拦截越界位图操作，记录安全告警并返回错误码。 |
| `ERR_DERIVATION_SCHEMA_MISMATCH` | ClassRevision 与 Trait 定义的组件大小不符 | Layer-K / Derivation | P0 (Critical) | 阻断实体状态推导，回退使用基类纯静态内存块。 |
| `ERR_DELTA_BUFFER_OVERFLOW` | 局部覆盖写入范围超过 32 字节内联上限 | Layer-K / LocalDelta | P1 (High) | 拒绝本次字段写入并返回 `ERR_SPARSE_SET_OUT_OF_BOUNDS`，原有字段、脏位和覆盖计数保持不变；调用方调整字段布局后重试。 |
| `ERR_HANDLE_INVALID` | 实体代际与 LocalDelta 记录不匹配 | Layer-K / LocalDelta | P1 (High) | 拒绝应用差分覆盖，强制清理过期差分槽位。 |

---

## 6. 测试用例与环境 (Conformance Test Fixtures)

### 6.1 真实三层直和推导与优先级覆盖测试夹具 (Test Fixture: Three-Tier Derivation Invariants)
- **测试配置**：
  1. 基类 `Class_Human` 定义 `Health.max = 100`, `Health.current = 100`, `Speed = 5.0`；
  2. Trait `Trait_Berserker` 覆盖 `Speed = 8.0`；
  3. 实体 `Entity_1` 受到 30 点伤害，`LocalDelta` 记录 `Health.current = 70`（脏位设为 1）；
  4. 调用 `DeriveComponentState()`；
- **断言门禁**：
  - 计算状态严格满足：`Health.max == 100`（来自基类），`Speed == 8.0`（来自 Trait），`Health.current == 70`（来自 LocalDelta）；
  - 全过程零堆内存分配（Zero Dynamic Allocation），单实体推导耗时 $\le 25.0\,\text{ns}$。

### 6.2 真实 100,000 实体单帧批量状态推导基准压测 (Test Fixture: 100k Entity Batch Derivation)
- **测试配置**：
  - 对 100,000 个挂载三层状态的实体进行单核全量状态推导与求和；
- **断言门禁**：
  1. 100,000 个实体全量推导总耗时严格 $\le 0.45\,\text{ms}$（单核耗时）；
  2. 进程常驻内存严格稳定在 $\le 64.0\text{MB}$，AddressSanitizer 检出内存泄漏恒等于 $0\,\text{Bytes}$。

### 6.3 差分自愈压实 (Delta Compaction) 内存回收夹具 (Test Fixture: Delta Compaction Invariant)
- **测试配置**：
  - 实体受伤产生 `LocalDelta`；随后调用治疗技能将 `Health.current` 恢复至满血 100；
  - 触发 `CompactLocalDelta()`；
- **断言门禁**：
  1. 脏位图全部自动置零（`dirty_mask_lo == 0 && dirty_mask_hi == 0`）；
  2. 实体状态标志自动还原为纯衍生只读状态，无用内存完全回收。
