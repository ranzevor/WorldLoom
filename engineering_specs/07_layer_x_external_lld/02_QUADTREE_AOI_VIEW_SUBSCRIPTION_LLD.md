# [WorldLoom-SPEC-LLD-X02] Layer-X 基于四叉树的 AOI 视野订阅与动态实体管理详细设计说明书 (QuadTree AOI Subscription & Dynamic Entity Management - Low-Level Design)

> **文档唯一编号**：`WorldLoom-SPEC-LLD-X02`  
> **文档修订**：`v1.0.0`  
> **WorldLoom 设计依据**：`docs/design/14-server-and-network.md`, `docs/design/02-five-layer-architecture.md`, `docs/design/26-protocol-normative-specification.md`  
> **工程依赖**：`[Ref: WorldLoom-SPEC-REQ-001 §3 FR-X02]`, `[Ref: WorldLoom-SPEC-REQ-007 §2]`, `[Ref: WorldLoom-SPEC-REQ-008 §1.1, §2.1]`, `[Ref: WorldLoom-SPEC-ARCH-001 §1, §5]`, `[Ref: WorldLoom-SPEC-ICD-001 §1~§4]`, `[Ref: WorldLoom-SPEC-ICD-007 §1~§3]`, `[Ref: WorldLoom-SPEC-LLD-X01 §1~§3]`  

---

## 1. 基于四叉树与 9 宫格的 AOI (Area of Interest) 空间划分代数模型 (QuadTree & Grid AOI Formalism)

### 1.1 空间离散化与叶子单元格拓扑 (Spatial Discretization)
在 WorldLoom 外部网络服务层（Layer-X），单个服务端分片管辖 $1024\text{m} \times 1024\text{m}$ 宏观世界，底层空间被细分为 $64 \times 64 = 4,096$ 个尺寸为 $16\text{m} \times 16\text{m}$ 的紧凑叶子单元格（Leaf Cells）：

- **四叉树层级拓扑（Depth $D = 6$）**：
  - Root: $1024\text{m} \times 1024\text{m}$ (Level 0)
  - Level 1: $512\text{m} \times 512\text{m}$ (4 Nodes)
  - Level 2: $256\text{m} \times 256\text{m}$ (16 Nodes)
  - Level 3: $128\text{m} \times 128\text{m}$ (64 Nodes)
  - Level 4: $64\text{m} \times 64\text{m}$ (256 Nodes)
  - Level 5: $32\text{m} \times 32\text{m}$ (1,024 Nodes)
  - Level 6: $16\text{m} \times 16\text{m}$ (4,096 叶子节点)

- **视野订阅范围定义**：
  设玩家/客户端观察者处于空间坐标 $\mathbf{P} = (x, y)$，其所在叶子单元格坐标为 $C_0 = (\lfloor x / 16 \rfloor, \lfloor y / 16 \rfloor)$。标准视距 $R_{\text{aoi}} = 48.0\,\text{m}$ 对应覆盖观察者所在格及其外围 $3 \times 3$ 乃至 $5 \times 5$ 的单元格集合 $\mathcal{S}_{\text{AOI}}(\mathbf{P})$：
  $$\mathcal{S}_{\text{AOI}}(\mathbf{P}) = \left\{ (c_x, c_y) \mid |c_x - \lfloor x / 16 \rfloor| \le 1 \ \land \ |c_y - \lfloor y / 16 \rfloor| \le 1 \right\} \quad (\text{共计 } 9 \text{ 个叶子单元格})$$

```
+───────────────────────────────────────────────────────────────────────────────────────────────────+
|               9 宫格标准 AOI 视野订阅网格 (单格 16m x 16m, 总覆盖 48m x 48m)                       |
|               [ (cx-1, cy+1) ]    [ (cx, cy+1) ]    [ (cx+1, cy+1) ]                              |
|               [ (cx-1, cy)   ]    [ 玩家所在格 (cx,cy) ] [ (cx+1, cy)   ]                              |
|               [ (cx-1, cy-1) ]    [ (cx, cy-1) ]    [ (cx+1, cy-1) ]                              |
+───────────────────────────────────────────────────────────────────────────────────────────────────+
```

---

## 2. 增量订阅计算与边界交叉集合差分算法 (Incremental AOI Diffing & Border Crossing)

### 2.1 集合差分状态迁移方程 (Set Difference Equations)
当玩家移动跨越单元格边界（$C_{\text{old}} \to C_{\text{new}}$）时，Layer-X 触发集合差分计算以产生精确的网络增量事件：

1. **进入视野集合（Enter Set）**：
   $$\mathcal{E}_{\text{enter}} = \mathcal{S}_{\text{AOI}}(C_{\text{new}}) \setminus \mathcal{S}_{\text{AOI}}(C_{\text{old}})$$
   - 向客户端分发 `MSG_SPAWN_ENTITY`（包含完整的 ClassRevision 元数据与当前状态快照）；
2. **离开视野集合（Leave Set）**：
   $$\mathcal{E}_{\text{leave}} = \mathcal{S}_{\text{AOI}}(C_{\text{old}}) \setminus \mathcal{S}_{\text{AOI}}(C_{\text{new}})$$
   - 向客户端分发 `MSG_DESPAWN_ENTITY`（仅需 8 字节 EntityHandle）；
3. **维持视野集合（Maintain Set）**：
   $$\mathcal{E}_{\text{maintain}} = \mathcal{S}_{\text{AOI}}(C_{\text{new}}) \cap \mathcal{S}_{\text{AOI}}(C_{\text{old}})$$
   - 持续参与单帧 60Hz `DeltaBlockPDU` 增量广播。

---

## 3. 紧凑四叉树节点数据结构与内存排布 (QuadTree Memory Layout)

### 3.1 四叉树节点结构体 (QuadTreeNodePOD: 64 Bytes)

```cpp
#pragma pack(push, 1)
struct alignas(64) QuadTreeNodePOD {
    std::array<uint32_t, 4> child_indices; // 4 个子节点在数组中的索引 (16B)
    uint32_t parent_index;                 // 父节点索引 (4B)
    uint8_t  depth;                        // 节点深度 (0 ~ 6) (1B)
    uint8_t  is_leaf;                      // 是否为叶子节点 (1: 叶子, 0: 分支) (1B)
    uint16_t entity_count;                 // 节点内当前包含的实体数量 (2B)
    float    bounds_min[2];                // 空间轴对齐包围盒最小点 (8B)
    float    bounds_max[2];                // 空间轴对齐包围盒最大点 (8B)
    uint32_t first_entity_idx;             // 实体链表表头索引 (4B)
    uint8_t  reserved_padding[20];         // 严格填充补齐至 64 字节 (20B)
};
#pragma pack(pop)
static_assert(sizeof(QuadTreeNodePOD) == 64, "QuadTreeNodePOD must be exactly 64 bytes");
static_assert(alignof(QuadTreeNodePOD) == 64, "QuadTreeNodePOD must have 64-byte alignment");
```

### 3.2 全局静态四叉树内存池与实体链表 (Static Memory Pool: 384KB)

```cpp
template <size_t kMaxEntities = 131072>
class alignas(64) QuadTreeSpatialIndex {
public:
    QuadTreeSpatialIndex() noexcept {
        nodes_.fill(QuadTreeNodePOD{});
        entity_next_.fill(0xFFFFFFFFu);
        entity_prev_.fill(0xFFFFFFFFu);
    }

    // 更新实体所属叶子节点。
    void MoveEntity(uint32_t entity_idx, uint32_t old_leaf_idx, uint32_t new_leaf_idx) noexcept {
        if (old_leaf_idx == new_leaf_idx) return;

        // 1. 从旧叶子节点链表中脱链
        uint32_t prev = entity_prev_[entity_idx];
        uint32_t next = entity_next_[entity_idx];
        if (prev != 0xFFFFFFFFu) entity_next_[prev] = next;
        else nodes_[old_leaf_idx].first_entity_idx = next;
        if (next != 0xFFFFFFFFu) entity_prev_[next] = prev;
        nodes_[old_leaf_idx].entity_count--;

        // 2. 头插法压入新叶子节点链表
        uint32_t old_head = nodes_[new_leaf_idx].first_entity_idx;
        entity_next_[entity_idx] = old_head;
        entity_prev_[entity_idx] = 0xFFFFFFFFu;
        if (old_head != 0xFFFFFFFFu) entity_prev_[old_head] = entity_idx;
        nodes_[new_leaf_idx].first_entity_idx = entity_idx;
        nodes_[new_leaf_idx].entity_count++;
    }

private:
    std::array<QuadTreeNodePOD, 5461> nodes_; // 6 层四叉树总节点数: (4^7 - 1) / 3 = 5461 (349KB)
    std::array<uint32_t, kMaxEntities> entity_next_;
    std::array<uint32_t, kMaxEntities> entity_prev_;
};
```

---

## 4. 边界交叉差分算法实现 (AOI Diff Algorithm Implementation)

```cpp
struct AOIDiffResult {
    std::array<uint16_t, 9> enter_cells{};
    uint8_t enter_count = 0;
    std::array<uint16_t, 9> leave_cells{};
    uint8_t leave_count = 0;
};

[[nodiscard]] inline uint16_t CellCoordsToLeafIdx(int32_t cx, int32_t cy) noexcept {
    return static_cast<uint16_t>((cy & 63) * 64 + (cx & 63));
}

[[nodiscard]] AOIDiffResult ComputeAOICellDiff(
    int32_t old_cx, int32_t old_cy,
    int32_t new_cx, int32_t new_cy
) noexcept {
    AOIDiffResult result;
    if (old_cx == new_cx && old_cy == new_cy) return result;

    // 提取旧 9 宫格与新 9 宫格
    std::array<bool, 4096> old_mask{};
    for (int32_t dy = -1; dy <= 1; ++dy) {
        for (int32_t dx = -1; dx <= 1; ++dx) {
            old_mask[CellCoordsToLeafIdx(old_cx + dx, old_cy + dy)] = true;
        }
    }

    std::array<bool, 4096> new_mask{};
    for (int32_t dy = -1; dy <= 1; ++dy) {
        for (int32_t dx = -1; dx <= 1; ++dx) {
            uint16_t idx = CellCoordsToLeafIdx(new_cx + dx, new_cy + dy);
            new_mask[idx] = true;
            if (!old_mask[idx]) {
                result.enter_cells[result.enter_count++] = idx; // 新进入
            }
        }
    }

    for (int32_t dy = -1; dy <= 1; ++dy) {
        for (int32_t dx = -1; dx <= 1; ++dx) {
            uint16_t idx = CellCoordsToLeafIdx(old_cx + dx, old_cy + dy);
            if (!new_mask[idx]) {
                result.leave_cells[result.leave_count++] = idx; // 离开
            }
        }
    }

    return result;
}
```

---

## 5. 错误矩阵、安全断言与边界守卫 (Error Matrix & Safety Bounds)

| 错误代码 (Spec 28) | 触发判定条件 | 发生子系统/算子 | 严重级别 | 系统降级与自愈策略 |
|---|---|---|---|---|
| `ERR_AOI_QUADTREE_OUT_OF_BOUNDS` | 实体坐标处于 $1024\text{m} \times 1024\text{m}$ 外部 | Layer-X / QuadTree | P1 (High) | 强制截断坐标投影至边缘最近的叶子网格。 |
| `ERR_AOI_CELL_ENTITY_OVERFLOW` | 单个叶子单元格实体数超过 2,048 上限 | Layer-X / SpatialIndex | P1 (High) | 触发空间拥挤告警，截断非玩家实体的视野广播。 |
| `ERR_AOI_DIFF_SET_CORRUPTED` | 集合差分输出重叠实体或产生死循环 | Layer-X / AOI | P0 (Critical) | 强制向客户端发送全量视野刷新帧（Full Resync）。 |

---

## 6. 测试用例与环境 (Conformance Test Fixtures)

九宫格集合差分的优化目标为单次 10 纳秒；水平跨格夹具的负载与 25 纳秒验收预算见 6.1。节点迁移的性能目标为单次 15 纳秒。

### 6.1 玩家水平跨格增量订阅与反向离开测试夹具 (Test Fixture: Grid Crossing Diff Invariant)
- **测试配置**：
  - 玩家从 $(15.0, 15.0)$（单元格 $(0, 0)$）水平右移至 $(17.0, 15.0)$（单元格 $(1, 0)$）；
  - 调用 `ComputeAOICellDiff()`；
- **断言门禁**：
  1. `enter_count` 严格等于 3（新进入右侧一列 3 个单元格 $(2, -1), (2, 0), (2, 1)$）；
  2. `leave_count` 严格等于 3（离开左侧一列 3 个单元格 $(-1, -1), (-1, 0), (-1, 1)$）；
  3. 差分计算耗时严格 $\le 25.0\,\text{ns}$。

### 6.2 131,072 实体空间四叉树静态内存池零泄漏夹具 (Test Fixture: QuadTree Zero-Heap Invariant)
- **测试配置**：
  - 预分配全局静态四叉树，向场景随机插入 131,072 个实体，连续执行 100,000 次空间移动；
- **断言门禁**：
  1. 节点与链表内存常驻严格稳定在 $\le 1.5\text{MB}$；
  2. 运行时动态堆内存分配调用次数恒等于 0，AddressSanitizer 检出内存泄漏恒等于 $0\,\text{Bytes}$。

### 6.3 1,000 玩家高频并发 AOI 更新压测门禁 (Test Fixture: 1000 Players AOI Stress)
- **测试配置**：
  - 1,000 个活跃玩家与 20,000 个动态实体在场景中全速移动，单帧执行全量 AOI 差分与广播筛选；
- **断言门禁**：
  1. 1,000 玩家单帧 AOI 差分与实体分发筛选总耗时严格 $\le 0.35\,\text{ms}$（单核耗时）；
  2. 广播实体匹配准确率 $100.0\%$，无幽灵实体残留或漏发。
