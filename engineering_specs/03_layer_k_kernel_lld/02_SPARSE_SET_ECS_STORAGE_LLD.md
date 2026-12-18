# [WorldLoom-SPEC-LLD-K02] Layer-K 稀疏-稠密分列组件表详细设计说明书 (Sparse-Set ECS Storage - Low-Level Design)

> **文档唯一编号**：`WorldLoom-SPEC-LLD-K02`  
> **文档修订**：`v1.1.0`  
> **WorldLoom 设计依据**：`docs/design/03-kernel-world-algebra.md`, `docs/design/20-world-meta-model.md`, `docs/design/16-observability-benchmark-security.md`  
> **工程依赖**：`[Ref: WorldLoom-SPEC-REQ-001 §3 FR-K02]`, `[Ref: WorldLoom-SPEC-REQ-003 §3]`, `[Ref: WorldLoom-SPEC-REQ-008 §2.1]`, `[Ref: WorldLoom-SPEC-ARCH-001 §1, §3]`  

---

## 1. Sparse-Set ECS 分列存储内存架构与 Cache 对齐 (Sparse-Set Memory Architecture)

### 1.1 核心数据结构与连续内存布局 (Memory Layout & Topology)
在 WorldLoom 引擎内核中，每个组件类型维护一张独立的分列式稀疏-稠密集合表 `ComponentTable<T>`。通过将索引与真实数据分离，实现 $\mathcal{O}(1)$ 复杂度的查找、插入、更新与删除，同时保证数据在物理内存中紧凑连续无碎片：

```
[ 1. 稀疏索引数组 Sparse Array (固定 131,072 槽位, 按 EntityIndex 寻址, 512KB) ]
Slot:      0      1      2      3     ...    Index(e)=42   ...   131071
DenseIdx: [ 0 ]  [ 1 ]  [ N/A] [ 2 ]  ...   [ DenseIdx=3 ] ...  [ N/A ]
                                                    │
                                                    ▼
[ 2. 稠密实体句柄数组 Dense Handles Array (紧凑连续, 无任何空洞, 1.0MB) ]
DenseIdx:      0                   1                   2                   3
EntityHandle: [ (idx=0, gen=1) ]  [ (idx=1, gen=1) ]  [ (idx=3, gen=2) ]  [ (idx=42, gen=1) ]
                                                    │ (同一下标严格 1:1 映射)
                                                    ▼
[ 3. 稠密组件数据数组 Dense Component Data Array (紧凑 POD 数据, 64B Cache对齐) ]
ComponentData:[ Transform_0   ]  [ Transform_1   ]  [ Transform_3   ]  [ Transform_42  ]
```

### 1.2 C++20 泛型模板与静态断言 (ComponentTable Class Template)

```cpp
template <typename TComponent, uint32_t kMaxEntities = 131072>
class alignas(64) ComponentTable {
public:
    static_assert(std::is_trivially_copyable_v<TComponent>, "Component must be trivially copyable POD");
    static_assert(alignof(TComponent) <= 64, "Component alignment must fit within cache line");
    static_assert(sizeof(TComponent) > 0, "Component size must be non-zero");

    ComponentTable() : count_(0) {
        sparse_indices_.fill(kInvalidIndex);
        dense_handles_.fill(EntityHandle{ .index = UINT32_MAX, .generation = 0 });
        dense_components_.resize(kMaxEntities); // 预分配连续内存，零运行期扩容
    }

    [[nodiscard]] uint32_t Size() const noexcept { return count_; }
    [[nodiscard]] bool Empty() const noexcept { return count_ == 0; }
    [[nodiscard]] TComponent* Data() noexcept { return dense_components_.data(); }
    [[nodiscard]] const TComponent* Data() const noexcept { return dense_components_.data(); }
    [[nodiscard]] const EntityHandle* Handles() const noexcept { return dense_handles_.data(); }

private:
    static constexpr uint32_t kInvalidIndex = UINT32_MAX;
    static constexpr uint32_t kMask = kMaxEntities - 1;

    std::array<uint32_t, kMaxEntities> sparse_indices_;
    std::array<EntityHandle, kMaxEntities> dense_handles_;
    std::vector<TComponent> dense_components_; // 64 字节对齐连续内存区
    uint32_t count_;
};
```

---

## 2. $\mathcal{O}(1)$ 常数时间基础算子与末尾交换删除算法 (Swap-and-Pop Deletion Algorithm)

### 2.1 极速判定与访问算子 (Contains & Get: O(1) Time)

```cpp
    // 包含性双向安全校验 (杜绝悬垂句柄与代际过期)
    [[nodiscard]] bool Contains(EntityHandle handle) const noexcept {
        if (handle.index >= kMaxEntities || !handle.IsValid()) [[unlikely]] {
            return false;
        }
        uint32_t dense_idx = sparse_indices_[handle.index];
        return (dense_idx < count_) && (dense_handles_[dense_idx] == handle);
    }

    // 获取可变组件指针 (O(1) 无锁直接索引)
    [[nodiscard]] TComponent* Get(EntityHandle handle) noexcept {
        if (!Contains(handle)) [[unlikely]] return nullptr;
        return &dense_components_[sparse_indices_[handle.index]];
    }

    // 获取只读组件指针 (O(1))
    [[nodiscard]] const TComponent* Get(EntityHandle handle) const noexcept {
        if (!Contains(handle)) [[unlikely]] return nullptr;
        return &dense_components_[sparse_indices_[handle.index]];
    }
```

### 2.2 插入与更新算子 (Emplace: O(1) Time)

```cpp
    // 插入或就地更新实体组件
    bool Emplace(EntityHandle handle, const TComponent& component) noexcept {
        if (handle.index >= kMaxEntities || !handle.IsValid()) [[unlikely]] {
            return false;
        }

        if (Contains(handle)) {
            // 已存在: 原位更新
            dense_components_[sparse_indices_[handle.index]] = component;
            return true;
        }

        if (count_ >= kMaxEntities) [[unlikely]] {
            return false; // 组件表已满
        }

        // 末尾追加新元素
        uint32_t dense_idx = count_++;
        dense_handles_[dense_idx] = handle;
        dense_components_[dense_idx] = component;
        sparse_indices_[handle.index] = dense_idx;

        return true;
    }
```

### 2.3 末尾交换删除算法 (Swap-and-Pop Algorithm: O(1) Time)

```cpp
    // 末尾交换删除算子 (保证 Dense 数组永远紧凑连续，无任何内存空洞)
    bool Remove(EntityHandle handle) noexcept {
        if (!Contains(handle)) [[unlikely]] {
            return false;
        }

        uint32_t dense_idx = sparse_indices_[handle.index];
        uint32_t last_dense_idx = --count_;

        if (dense_idx != last_dense_idx) {
            // 1. 将末尾实体搬移至被删除的槽位
            EntityHandle last_handle = dense_handles_[last_dense_idx];
            dense_handles_[dense_idx] = last_handle;
            dense_components_[dense_idx] = dense_components_[last_dense_idx];

            // 2. 更新末尾实体在 Sparse 数组中的索引映射
            sparse_indices_[last_handle.index] = dense_idx;
        }

        // 3. 将被删除实体的 Sparse 映射置为无效
        sparse_indices_[handle.index] = kInvalidIndex;
        return true;
    }
```

---

## 3. 组件类型注册表与 256 位原型签名位图 (Component Registry & Archetype Mask)

### 3.1 实体原型签名位图 (Entity Archetype Bitset)
内核维护 256 位的全局组件原型位掩码 `ArchetypeMask`，用于快速判定实体是否挂载特定组件组合：

```cpp
using ArchetypeMask = std::bitset<256>;

struct EntityArchetypeRecord {
    ArchetypeMask component_mask; // 挂载组件类型位图 (32B)
    uint32_t      class_rev_id;   // 所属类版本 ID (4B)
    uint32_t      flags;          // 实体状态标志 (4B)
};
```

### 3.2 多组件联合查询迭代器 (Multi-Component Query Iterator)
在执行多组件联合系统遍历（如 `Transform` + `Velocity` + `Combustion`）时，系统采用驱动集（Driver Set）优化策略：

```cpp
template <typename TDriver, typename... TOthers>
class MultiComponentView {
public:
    MultiComponentView(
        ComponentTable<TDriver>& driver_table,
        ComponentTable<TOthers>&... other_tables
    ) : driver_(driver_table), others_(std::tie(other_tables...)) {}

    template <typename TFunc>
    void ForEach(TFunc&& func) noexcept {
        const uint32_t total = driver_.Size();
        const EntityHandle* handles = driver_.Handles();
        TDriver* driver_data = driver_.Data();

        for (uint32_t i = 0; i < total; ++i) {
            EntityHandle h = handles[i];
            // 快速通过 Sparse 数组校验是否同时拥有其他全部组件
            if ((std::get<ComponentTable<TOthers>&>(others_).Contains(h) && ...)) {
                func(h, driver_data[i], (*std::get<ComponentTable<TOthers>&>(others_).Get(h))...);
            }
        }
    }

private:
    ComponentTable<TDriver>& driver_;
    std::tuple<ComponentTable<TOthers>&...> others_;
};
```

---

## 4. 只读切片导出与并发安全模型 (Read-Only Export & Concurrency)

- **Single-Writer Multi-Reader (SWMR) 架构**：
  - **写入阶段（Mutation Phase）**：仅在 Main Tick 物理主线程由 OCC 事务提交器统一串行调用 `Emplace()` 与 `Remove()`，杜绝并发写冲突；
  - **只读阶段（Execution Phase）**：Layer-D、Layer-S、Layer-X 并发读取时，通过 `std::span<const TComponent>` 直接访问连续紧凑的 `dense_components_` 内存区，享受硬件 CPU L1 缓存流式预取加速，零锁零阻塞。

---

## 5. 错误矩阵、安全断言与边界守卫 (Error Matrix & Safety Bounds)

| 错误代码 (Spec 28) | 触发判定条件 | 发生子系统/算子 | 严重级别 | 系统降级与自愈策略 |
|---|---|---|---|---|
| `ERR_COMPONENT_OUT_OF_BOUNDS` | 句柄索引 `index >= 131072` | Layer-K / SparseSet | P0 (Critical) | 拦截指针越界，记录严重告警并返回错误码。 |
| `ERR_COMPONENT_NOT_FOUND` | 访问未挂载组件的实体 | Layer-K / SparseSet | P2 (Medium) | 返回 `nullptr` 空指针，回退使用基类版本默认值计算。 |
| `ERR_COMPONENT_TABLE_CAPACITY_EXCEEDED` | 挂载实体总数达到 131,072 上限 | Layer-K / SparseSet | P0 (Critical) | 拒绝本次插入并保留原表。容量调整或抽象转换由调度器依身份、义务、查询及误差保留契约执行，成功后再重试。 |
| `ERR_HANDLE_INVALID` | 传入的实体代际与槽位代际不匹配 | Layer-K / SparseSet | P1 (High) | 拦截非法访问，拒绝修改并阻止数据竞争。 |

---

## 6. 测试用例与环境 (Conformance Test Fixtures)

### 6.1 真实 Swap-and-Pop 删除与稠密连续性断言夹具 (Test Fixture: Swap-and-Pop Invariants)
- **测试配置**：
  1. 依次插入 5 个实体 $H_0, H_1, H_2, H_3, H_4$ 及其对应 `Transform` 组件；
  2. 调用 `Remove(H_1)` 删除中间槽位实体；
- **断言门禁**：
  - `Size()` 严格从 5 变为 4；
  - 原末尾实体 $H_4$ 移动至 Dense 数组下标 1 处，`dense_handles_[1] == H_4`；
  - `sparse_indices_[H_4.index] == 1`（映射无缝更新）；
  - `Contains(H_1)` 严格返回 `false`，`Get(H_1)` 严格返回 `nullptr`；
  - Dense 数组前 4 个元素内存紧凑连续，无任何间隙空洞。

### 6.2 真实 100,000 实体单组件全量遍历基准压测 (Test Fixture: 100k Entity Iteration)
- **测试配置**：
  - 在 `ComponentTable<TransformPOD>` 中装填 100,000 个真实实体组件；
  - 执行单核连续线性遍历与向量求和；
- **断言门禁**：
  1. 100,000 实体全量单核遍历耗时严格 $\le 0.15\,\text{ms}$（得益于连续内存 Cache 预取）；
  2. 内存常驻严格 $\le 64.0\text{MB}$，零动态堆内存扩容，AddressSanitizer 检出内存泄漏恒等于 $0\,\text{Bytes}$。

### 6.3 真实多组件联合查询遍历符合性夹具 (Test Fixture: Multi-Component View Stress)
- **测试配置**：
  - 100,000 个实体挂载 `Transform`，其中 20,000 个同时挂载 `Combustion`；
  - 使用 `MultiComponentView` 进行联合遍历更新；
- **断言门禁**：
  1. 精准遍历并更新 20,000 个目标实体，无任何多余漏判或错判；
  2. 联合遍历总耗时严格 $\le 0.25\,\text{ms}$。
