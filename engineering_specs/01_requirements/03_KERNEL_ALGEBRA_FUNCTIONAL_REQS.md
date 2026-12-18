# [WorldLoom-SPEC-REQ-003] 内核代数与三层状态推导功能需求规格说明书 (Kernel Algebra & Three-Tier State Derivation - Functional Requirements)

> **文档唯一编号**：`WorldLoom-SPEC-REQ-003`  
> **文档修订**：`v1.1.0`  
> **WorldLoom 设计依据**：`docs/design/03-kernel-world-algebra.md`, `docs/design/04-world-class-evolution.md`, `docs/design/20-world-meta-model.md`, `docs/design/24-rule-constraint-authority-model.md`  
> **工程依赖**：`[Ref: WorldLoom-SPEC-REQ-001 §2 AXIOM-001~007]`, `[Ref: WorldLoom-SPEC-REQ-001 §3 FR-K01~K10]`, `[Ref: WorldLoom-SPEC-REQ-002 §1~§3]`  

---

## 1. 代数句柄生命周期状态机与内存模型 (Algebraic Handle Lifecycle State Machine & Memory Model)

本文的定长句柄、组件表和容量属于原生参考适配。世界定义保留稳定身份和确切类依赖，具象化转换满足身份、义务、查询与误差契约后再回收局部存储。完整类定义和全部父类、Trait 约束按 [K04](../03_layer_k_kernel_lld/04_CLASS_REVISION_C3_MRO_REGISTRY_LLD.md) 解释。

### 1.1 实体句柄二进制内存布局 (Binary Memory Layout)
在 WorldLoom 引擎内核中，所有世界实体必须通过固定 8 字节（64 位）无类型指针的安全代数句柄 `EntityHandle` 进行唯一寻址，严格杜绝裸指针与悬垂引用：

```cpp
// 严格 8 字节紧凑排列与 8 字节边界对齐
struct alignas(8) EntityHandle {
    uint32_t index;       // 全局实体槽位索引 (Slot Index, 范围: 0 ~ 2^32-1)
    uint32_t generation;  // 代际生命周期序号 (Generation Counter, 初始为 1)

    [[nodiscard]] constexpr bool IsValid() const noexcept {
        return generation != 0 && index != UINT32_MAX;
    }

    [[nodiscard]] constexpr uint64_t ToU64() const noexcept {
        return (static_cast<uint64_t>(generation) << 32) | static_cast<uint64_t>(index);
    }

    [[nodiscard]] static constexpr EntityHandle FromU64(uint64_t raw) noexcept {
        return EntityHandle{
            .index = static_cast<uint32_t>(raw & 0xFFFFFFFFULL),
            .generation = static_cast<uint32_t>(raw >> 32)
        };
    }

    constexpr bool operator==(const EntityHandle& other) const noexcept = default;
    constexpr auto operator<=>(const EntityHandle& other) const noexcept = default;
};
static_assert(sizeof(EntityHandle) == 8, "EntityHandle must be exactly 8 bytes");
static_assert(alignof(EntityHandle) == 8, "EntityHandle must have 8-byte alignment");
```

### 1.2 句柄生命周期有限状态机 (Handle Lifecycle FSM)

```
                       [ 0. 槽位未分配 (UNALLOCATED) ]
                                      │
                         AllocateSlot │ (AllocHandle, gen=1)
                                      ▼
                         [ 1. 活跃状态 (ACTIVE) ] ◄──────────────────────┐
                                      │                                  │
                       MarkTombstone  │ (FreeHandle)                     │
                                      ▼                                  │
                         [ 2. 墓碑状态 (TOMBSTONE) ]                     │
                                      │                                  │ RecycleSlot
                     RecycleToFreeList│ (Push to FreeQueue, gen++)       │ (AllocHandle, gen')
                                      ▼                                  │
                        [ 3. 空闲回收 (FREE_RECYCLED) ] ─────────────────┘
                                      │
                          gen == 2^32-1 (Generation Overflow)
                                      ▼
                        [ 4. 永久退役 (OVERFLOW_RETIRED) ]
```

- **状态转移规则与代际隔离**：
  1. **UNALLOCATED $\to$ ACTIVE**：槽位分配器初次分配索引 `index`，初始化代际序号 $\text{generation} = 1$；
  2. **ACTIVE $\to$ TOMBSTONE**：当实体被显式销毁时，将槽位置为墓碑状态，拒绝任何对其发起的新读写操作；
  3. **TOMBSTONE $\to$ FREE_RECYCLED**：在当前 Tick 帧末事务提交阶段，槽位代际单调递增 $\text{generation} \leftarrow \text{generation} + 1$，并推入空闲槽位循环队列（FreeQueue）；
  4. **FREE_RECYCLED $\to$ ACTIVE**：复用已有槽位 `index`，此时新实体持有新的 `generation`。所有持有旧句柄的访问通过 $\text{handle.generation} \neq \text{generations}[index]$ 触发 $O(1)$ 级 `ERR_HANDLE_INVALID` 拦截，杜绝 Use-After-Free；
  5. **FREE_RECYCLED $\to$ OVERFLOW_RETIRED**：若 $\text{generation} = 2^{32}-1$，该槽位触发永久退役保护，不再重新入队，防止代际回绕引发的历史悬垂冲突。

---

## 2. 三层状态直和推导模型与代数演算 (Three-Tier State Direct-Sum Derivation Model)

### 2.1 形式化代数系统定义 (Formal Algebraic System)
世界实体 $e \in E$ 在特定组件域 $C \in \mathcal{C}$ 上的最终可观察物理状态 $State(e, C)$，形式化定义为三层代数结构的直和演算（Direct-Sum Evaluation）：

$$State(e, C) = \left( ClassRevision(e).Defaults(C) \oplus \bigoplus_{t \in Traits(e)} TraitDefaults(t, C) \right) \oplus LocalDelta(e, C)$$

其中：
- **Tier 1: ClassRevision(e).Defaults(C)**：实体所绑定的不可变类版本定义的基类默认值，由 SHA-256 内容哈希严格锁死；
- **Tier 2: $\bigoplus TraitDefaults(t, C)$**：实体混入的 Trait 集合按 C3 线性化顺序（MRO）计算的叠加默认值；
- **Tier 3: LocalDelta(e, C)**：实体实例在其生命周期内被事务直接修改的局部差分补丁集（Local Delta PatchSet）。

### 2.2 直和算子 $\oplus$ 形式化规范与交换律定理 (Algebraic Direct-Sum Operator)
直和算子 $\oplus: \mathcal{S} \times \mathcal{S} \to \mathcal{S}$ 遵循非对称覆盖代数规则（Asymmetric Overlay Algebra）：

$$\forall f \in \text{Fields}(C): \quad (S_A \oplus S_B).f = \begin{cases} S_B.f & \text{若 } f \in \text{Domain}(S_B) \text{ 且 } S_B.f \neq \bot \\ S_A.f & \text{否则} \end{cases}$$

- **结合律保证**：$\forall S_1, S_2, S_3 \in \mathcal{S}, \quad (S_1 \oplus S_2) \oplus S_3 \equiv S_1 \oplus (S_2 \oplus S_3)$；
- **幺元存在性**：定义空补丁 $\emptyset_{\Delta}$，满足 $\forall S \in \mathcal{S}, \quad S \oplus \emptyset_{\Delta} \equiv \emptyset_{\Delta} \oplus S \equiv S$；
- **正交交换律定理**：若两笔局部差分 $\Delta_1, \Delta_2$ 的字段作用域正交，即 $\text{Fields}(\Delta_1) \cap \text{Fields}(\Delta_2) = \emptyset$，则满足局部交换律：
  $$\Delta_1 \oplus \Delta_2 \equiv \Delta_2 \oplus \Delta_1$$

### 2.3 模式约束子类型验证法则 (Constraint Subtyping Validation)
对于任意派生类或 Trait 混入，字段取值范围约束必须遵循单调收紧准则（Liskov 替换原则）：

$$\forall f \in \text{Fields}(C): \quad \text{Constraint}_{\text{derived}}(f) \subseteq \bigcap_{p \in \text{Parents}} \text{Constraint}_{p}(f)$$

若子类定义的字段取值空间超出父类交集约束，在类版本注册期抛出 `ERR_CONSTRAINT_VIOLATION` 错误，严禁非法类注册入库。

---

## 3. 稀疏-稠密分列组件存储架构 (Sparse-Set Component Storage Architecture)

### 3.1 内存层次布局与 Cache 对齐规范 (Cache-Aligned Sparse-Set Layout)

```
[ Sparse Array (按 EntityIndex 索引，固定上限 131,072) ]
Slot:    0     1     2     3     4     ...   Index(e)=42   ...
Value: [ 0 ] [ 1 ] [ N/A] [ 2 ] [ N/A] ...  [ DenseIdx=3 ] ...
                                                     │
                                                     ▼
[ Dense Packed Array (紧凑排列，连续内存，无任何空隙) ]
DenseIdx:      0                   1                   2                   3
EntityHandle: [ (idx=0, gen=1) ]  [ (idx=1, gen=1) ]  [ (idx=3, gen=2) ]  [ (idx=42, gen=1) ]
ComponentData:[ Transform_0   ]  [ Transform_1   ]  [ Transform_3   ]  [ Transform_42  ]
```

### 3.2 泛型 SparseSet 核心结构体定义 (SparseSet C++20 Definition)

```cpp
template <typename TComponent, uint32_t kMaxEntities = 131072>
class alignas(64) ComponentTable {
public:
    static_assert(std::is_trivially_copyable_v<TComponent>, "Component must be trivially copyable");
    static_assert(sizeof(TComponent) % 4 == 0, "Component size must be 4-byte multiple");

    ComponentTable() {
        sparse_indices_.fill(kInvalidIndex);
    }

    [[nodiscard]] bool Contains(EntityHandle handle) const noexcept {
        if (handle.index >= kMaxEntities) return false;
        uint32_t dense_idx = sparse_indices_[handle.index];
        return dense_idx < count_ && dense_handles_[dense_idx] == handle;
    }

    [[nodiscard]] TComponent* Get(EntityHandle handle) noexcept {
        if (!Contains(handle)) return nullptr;
        return &dense_components_[sparse_indices_[handle.index]];
    }

    [[nodiscard]] const TComponent* Get(EntityHandle handle) const noexcept {
        if (!Contains(handle)) return nullptr;
        return &dense_components_[sparse_indices_[handle.index]];
    }

    bool Insert(EntityHandle handle, const TComponent& value) noexcept {
        if (handle.index >= kMaxEntities || count_ >= kMaxEntities) return false;
        if (Contains(handle)) {
            dense_components_[sparse_indices_[handle.index]] = value;
            return true;
        }
        uint32_t dense_idx = count_++;
        dense_handles_[dense_idx] = handle;
        dense_components_[dense_idx] = value;
        sparse_indices_[handle.index] = dense_idx;
        return true;
    }

    bool Remove(EntityHandle handle) noexcept {
        if (!Contains(handle)) return false;
        uint32_t dense_idx = sparse_indices_[handle.index];
        uint32_t last_dense_idx = --count_;

        if (dense_idx != last_dense_idx) {
            // Swap with last element for O(1) removal
            EntityHandle last_handle = dense_handles_[last_dense_idx];
            dense_handles_[dense_idx] = last_handle;
            dense_components_[dense_idx] = dense_components_[last_dense_idx];
            sparse_indices_[last_handle.index] = dense_idx;
        }

        sparse_indices_[handle.index] = kInvalidIndex;
        return true;
    }

    [[nodiscard]] uint32_t Size() const noexcept { return count_; }
    [[nodiscard]] TComponent* Data() noexcept { return dense_components_.data(); }

private:
    static constexpr uint32_t kInvalidIndex = UINT32_MAX;
    std::array<uint32_t, kMaxEntities> sparse_indices_;
    std::array<EntityHandle, kMaxEntities> dense_handles_;
    std::vector<TComponent> dense_components_{kMaxEntities}; // 预分配固定连续堆内存
    uint32_t count_ = 0;
};
```

---

## 4. 核心算法伪代码与时空复杂度分析 (Core Algorithms & Complexity Analysis)

### 4.1 句柄分配与回收算法 (Handle Allocator: O(1) Time / O(N) Space)

```cpp
struct HandleAllocator {
    static constexpr uint32_t kCapacity = 131072;
    std::array<uint32_t, kCapacity> generations;
    std::array<uint32_t, kCapacity> free_queue;
    uint32_t head = 0;
    uint32_t tail = 0;
    uint32_t free_count = 0;

    void Initialize() noexcept {
        for (uint32_t i = 0; i < kCapacity; ++i) {
            generations[i] = 1;
            free_queue[i] = i;
        }
        head = 0;
        tail = 0;
        free_count = kCapacity;
    }

    [[nodiscard]] Result<EntityHandle, ErrorCode> Allocate() noexcept {
        if (free_count == 0) [[unlikely]] {
            return MakeError(ErrorCode::ERR_ENTITY_CAPACITY_EXCEEDED);
        }
        uint32_t slot = free_queue[head];
        head = (head + 1) % kCapacity;
        --free_count;

        return EntityHandle{ .index = slot, .generation = generations[slot] };
    }

    [[nodiscard]] ErrorCode Free(EntityHandle handle) noexcept {
        if (handle.index >= kCapacity) return ErrorCode::ERR_HANDLE_OUT_OF_BOUNDS;
        if (generations[handle.index] != handle.generation) return ErrorCode::ERR_HANDLE_INVALID;

        // 代际自增防止 Use-After-Free
        if (generations[handle.index] == UINT32_MAX - 1) [[unlikely]] {
            generations[handle.index] = UINT32_MAX; // 溢出退役
            return ErrorCode::SUCCESS;
        }

        generations[handle.index]++;
        free_queue[tail] = handle.index;
        tail = (tail + 1) % kCapacity;
        ++free_count;
        return ErrorCode::SUCCESS;
    }
};
```

### 4.2 三层状态直和求值算法 (Three-Tier State Derivation: O(1) Time)

```cpp
template <typename TComponent>
[[nodiscard]] Result<TComponent, ErrorCode> EvaluateEntityState(
    EntityHandle handle,
    const ClassRevisionTable& class_revisions,
    const TraitRegistry& trait_registry,
    const ComponentTable<TComponent>& local_deltas
) noexcept {
    // 1. 验证句柄合法性
    if (!handle.IsValid()) return MakeError(ErrorCode::ERR_HANDLE_INVALID);

    // 2. 获取 Tier 1: Class 基类默认值
    const auto* class_rev = class_revisions.LookupByEntity(handle);
    if (!class_rev) return MakeError(ErrorCode::ERR_CLASS_NOT_FOUND);
    TComponent resolved_state = class_rev->GetDefaultComponent<TComponent>();

    // 3. 叠加 Tier 2: Traits 默认值 (遵循 C3 线性化序列)
    const auto& traits = class_rev->GetTraitsMRO();
    for (TraitId tid : traits) {
        if (const auto* trait_defaults = trait_registry.GetDefaults<TComponent>(tid)) {
            resolved_state = DirectSumOverlay(resolved_state, *trait_defaults);
        }
    }

    // 4. 叠加 Tier 3: LocalDelta 实例局部差分
    if (const TComponent* local_delta = local_deltas.Get(handle)) {
        resolved_state = DirectSumOverlay(resolved_state, *local_delta);
    }

    return resolved_state;
}
```

| 算法名称 | 目标功能 | 时间复杂度 | 空间复杂度 | 缓存命中特性 |
|---|---|---|---|---|
| `AllocateHandle` | 分配新代数句柄 | $\mathcal{O}(1)$ 严格确定性 | $\mathcal{O}(1)$ 零动态分配 | 环形缓冲区顺序访问 |
| `FreeHandle` | 回收代数句柄并推进代际 | $\mathcal{O}(1)$ 严格确定性 | $\mathcal{O}(1)$ 零动态分配 | 数组直接索引 |
| `SparseSet.Insert` | 插入/更新实体组件 | $\mathcal{O}(1)$ 严格确定性 | $\mathcal{O}(1)$ 预分配内存 | 密集数组尾部追加 |
| `SparseSet.Remove` | 墓碑消除与尾部交换回收 | $\mathcal{O}(1)$ 严格确定性 | $\mathcal{O}(1)$ 零内存重排 | 仅 2 次连续内存搬移 |
| `EvaluateState` | 三层状态直和推导 | $\mathcal{O}(1)$ （Trait 深度 $\le 4$） | $\mathcal{O}(1)$ 栈空间寄存器 | 纯局部栈内存直和运算 |

---

## 5. 前置/后置条件、错误矩阵与自愈策略 (Pre/Post Conditions & Error Matrix)

| 错误代码 (Spec 28) | 触发前置判定条件 | 发生子系统/算子 | 严重级别 | 系统降级与自愈策略 |
|---|---|---|---|---|
| `ERR_HANDLE_INVALID` | `handle.gen != generations[idx]` | Layer-K / SparseSet | P1 (High) | 立即中止当前读写，向调用链返回 `std::nullopt` 空值，记录日志并阻断非法内存传播。 |
| `ERR_HANDLE_OUT_OF_BOUNDS` | `handle.index >= 131072` | Layer-K / Allocator | P0 (Critical) | 拦截指针越界，返回错误码并触发断言告警。 |
| `ERR_ENTITY_CAPACITY_EXCEEDED` | `free_count == 0` | Layer-K / Allocator | P0 (Critical) | 拒绝本次分配并保留已有状态。调度器可执行满足保留契约的转换，取得容量后重试。 |
| `ERR_CLASS_NOT_FOUND` | 所引用的确切类修订无法解析 | Layer-K / MetaModel | P1 (High) | 返回缺失依赖，拒绝本次实例化或恢复，保留旧状态及原存档。 |
| `ERR_CONSTRAINT_VIOLATION` | 子类取值域或覆写违反任一适用父类或 Trait 约束 | Layer-K / Lineage | P1 (High) | 注册期拒绝该非法 `ClassRevision` 入库，保留既有定义及实例。 |
| `ERR_COMPONENT_NOT_FOUND` | `sparse_indices[idx] == kInvalid` | Layer-K / SparseSet | P2 (Medium) | 返回缺失组件。字段求值仅在定义明确允许时使用默认值，必要依赖缺失时返回具体失败。 |

---

## 6. 测试用例与环境 (Conformance Test Fixtures)

### 6.1 真实代数句柄 Use-After-Free 拦截夹具 (Test Fixture: Handle UAF Guard)
- **输入序列**：
  1. 调用 `AllocHandle()` 得到 `H1 = { index: 42, generation: 1 }`；
  2. 写入组件 `Transform { x: 10.0f, y: 20.0f }`；
  3. 调用 `FreeHandle(H1)`，槽位代际自增为 2 并推入 FreeQueue；
  4. 调用 `AllocHandle()` 复用槽位 42，得到 `H2 = { index: 42, generation: 2 }`；
  5. 持有旧句柄 `H1` 尝试读取 `Transform`。
- **断言门禁**：
  - `Contains(H1)` 恒返回 `false`；
  - `Get(H1)` 恒返回 `nullptr`，错误码 `ERR_HANDLE_INVALID`；
  - `Get(H2)` 返回新分配的组件默认值，数据完全隔离。

### 6.2 真实 100,000 实体三层状态直和推导高通量压测 (Test Fixture: 100k Entities Derivation)
- **测试配置**：
  - 真实预分配 131,072 槽位 SparseSet；
  - 批量分配 100,000 个活跃实体，随机挂载 `Transform` (16B) 与 `Combustion` (16B) 组件；
  - 50% 实体设置 `LocalDelta` 覆盖字段；
- **断言门禁**：
  1. 100,000 个实体的单轮三层状态直和推导耗时严格 $\le 2.50\text{ms}$（单核耗时）；
  2. 内存总量严格 $\le 24.0\text{MB}$，零堆内存扩容，AddressSanitizer 检出内存泄漏 0 字节。
