# [WorldLoom-SPEC-LLD-K03] Layer-K 双向 CSR 二元拓扑与关系投影存储详细设计说明书 (Bi-Directional CSR Graph Storage - Low-Level Design)

> **文档唯一编号**：`WorldLoom-SPEC-LLD-K03`  
> **文档修订**：`v1.1.0`  
> **WorldLoom 设计依据**：`docs/design/03-kernel-world-algebra.md`, `docs/design/25-unified-world-graph-model.md`, `docs/design/20-world-meta-model.md`  
> **工程依赖**：`[Ref: WorldLoom-SPEC-REQ-001 §3 FR-K03]`, `[Ref: WorldLoom-SPEC-REQ-003 §1, §4]`, `[Ref: WorldLoom-SPEC-REQ-008 §2.1]`, `[Ref: WorldLoom-SPEC-ARCH-001 §1, §5]`  

---

## 1. 双向压缩稀疏行 (Bi-Directional CSR) 拓扑存储架构与内存布局 (CSR Topology & Memory Layout)

### 1.1 核心数据结构与连续内存布局 (Memory Layout & Topology)
本规格定义二元拓扑存储及关系查询投影的参考配置。正式关系按稳定关系身份、角色端点及生命周期解释，原生事实入口见 [world_relations.hpp](../../src/kernel/include/worldloom/kernel/world_relations.hpp) 中的 RelationEndpoint、RelationFactSpec、RelationFact 和 RelationState。

CSR 投影声明源事实映射、实际修订、覆盖、聚合及更新条件，同一双方的多份关系按各自身份裁定。操作通过事实映射形成所需拓扑变化，语义由[关系投影契约](../../docs/design/25-unified-world-graph-model.md#关系事实与查询投影)拥有。下图说明双向拓扑的逻辑组织。

```
[ 1. Out-CSR 出边拓扑存储 (按源实体 Source Entity Index 索引) ]
out_row_offsets_: [ 0 ] ───► [ 2 ] ───► [ 5 ] ───► [ 5 ] ───► ... ───► [ TotalOutEdges ]
                    │          │          │
                    ▼          ▼          ▼
out_col_dst_:     [ E1, E2 ] [ E0, E3, E4 ] [ (无出边) ] ...
out_edge_props_:  [ P0, P1 ] [ P2, P3, P4 ] [ (无属性) ] ...

[ 2. In-CSR 入边拓扑存储 (按目标实体 Target Entity Index 索引, 结构完全对称) ]
in_row_offsets_:  [ 0 ] ───► [ 1 ] ───► [ 3 ] ───► [ 4 ] ───► ... ───► [ TotalInEdges ]
                    │          │          │
                    ▼          ▼          ▼
in_col_src_:      [ E1 ]     [ E0, E2 ]   [ E3 ]     ...
in_edge_props_:   [ P0 ]     [ P1, P2 ]   [ P3 ]     ...
```

### 1.2 紧凑边属性结构体定义 (RelationEdgePayload: 16 Bytes)

```cpp
enum class RelationType : uint16_t {
    REL_OWNS_ITEM         = 0x0001, // 拥有物品所有权
    REL_MEMBER_OF_FACTION = 0x0002, // 隶属于某阵营/组织
    REL_HOSTILE_AGAINST   = 0x0003, // 处于敌对仇恨状态
    REL_ATTACHED_TO_PARENT= 0x0004, // 物理依附/刚体父子连接
    REL_TRADE_PARTNER     = 0x0005, // 商业贸易伙伴
    REL_FOLLOWING_LEADER  = 0x0006  // 跟随领袖编队
};

#pragma pack(push, 1)
struct alignas(16) RelationEdgePayload {
    RelationType relation_type;      // 关系类型枚举 (2B)
    uint16_t     flags;              // 属性标志位 (2B)
    float        weight;             // 关系强度权重/好感度标量 (4B)
    uint32_t     created_world_rev;  // 关系建立的世界版本号 (4B)
    uint32_t     reserved_padding;   // 对齐填充 (4B)
};
#pragma pack(pop)
static_assert(sizeof(RelationEdgePayload) == 16, "RelationEdgePayload must be exactly 16 bytes");
static_assert(alignof(RelationEdgePayload) == 16, "RelationEdgePayload must align to 16 bytes");
```

### 1.3 当前原生拓扑接口及容量

`BiDirectionalCSRGraph<131072, 524288>` 的实际接口见 [csr_graph.hpp](../../src/kernel/include/worldloom/kernel/csr_graph.hpp)，默认容量为 131,072 个节点和 524,288 条边。图使用双向行偏移、完整句柄列、边载荷和节点代际，查询按其实际布局和来源语境解释。

| 入口 | 行为及条件 |
|---|---|
| `BuildFromEdges(span<const EdgeRecord>)` | 在独立候选中构建并在成功后交换，失败返回 false 并保留原图 |
| `GetOutNeighborHandles`、`GetInNeighborHandles` | 按节点索引返回借用句柄切片，越界、空行或无效偏移返回空切片 |
| `GetOutEdgeProperties`、`GetInEdgeProperties` | 读取与邻接顺序对应的载荷切片 |
| `HasEdge`、`GetEdgeWeight` | 带句柄查询检查完整代际，缺边时权重结果为 0，零权重边通过存在查询区分 |
| `GetNodeHandle`、`MatchesNode` | 读取实际节点句柄及检查完整代际 |
| `TotalEdges`、`MaxNodes`、`MaxEdges`、`Clear` | 查询已用及容量，或清空当前拓扑 |

构建检查容量、句柄、索引、权重和同索引代际一致性，批量构建保留实际输入边。返回切片的寿命由图及宿主读取资格管理，更新与并发读取由宿主协调。

默认两套句柄列及两套 16 字节载荷列的静态容量为 24 MiB，双向行偏移和节点代际另约 1.5 MiB。资源准入按实际容量及构建临时空间核对，第 5.2 节的 16.0MB 是所列负载的验收目标，满足该目标的容量及存储方案单独声明并实测。

---

## 2. 动态边增删暂存池与帧末增量合并 (Dynamic Edge Mutation & Delta Merging)

### 2.1 动态边暂存缓冲区 (DeltaEdgeBuffer)
由于标准 CSR 数组在中间插入边需要移动后续全量内存，WorldLoom 采用“静态 CSR 快照 + 动态 Delta 暂存池”的双层混合架构：

```cpp
struct PendingEdgeOp {
    enum class Op : uint8_t { INSERT = 1, REMOVE = 2 } op;
    EntityHandle src;
    EntityHandle dst;
    RelationEdgePayload payload;
};

template <uint32_t kMaxDeltaOps = 4096>
class alignas(64) DeltaEdgeBuffer {
public:
    void Clear() noexcept { op_count_ = 0; }

    bool AddInsert(EntityHandle src, EntityHandle dst, RelationEdgePayload props) noexcept {
        if (op_count_ >= kMaxDeltaOps) return false;
        ops_[op_count_++] = PendingEdgeOp{ .op = PendingEdgeOp::Op::INSERT, .src = src, .dst = dst, .payload = props };
        return true;
    }

    bool AddRemove(EntityHandle src, EntityHandle dst, RelationType rel_type) noexcept {
        if (op_count_ >= kMaxDeltaOps) return false;
        ops_[op_count_++] = PendingEdgeOp{ .op = PendingEdgeOp::Op::REMOVE, .src = src, .dst = dst, .payload = { .relation_type = rel_type } };
        return true;
    }

    [[nodiscard]] std::span<const PendingEdgeOp> GetOps() const noexcept {
        return std::span<const PendingEdgeOp>(ops_.data(), op_count_);
    }

private:
    std::array<PendingEdgeOp, kMaxDeltaOps> ops_;
    uint32_t op_count_ = 0;
};
```

### 2.2 当前增量入口及失败结果

当前入口为模板成员 `graph.ConsolidateDelta(delta_buffer)`，返回 bool。空增量返回 true，非空输入先提取完整边集，在临时边集中按入队顺序处理，最后调用 `BuildFromEdges` 构建和交换。

INSERT 更新首个起点、终点及类型匹配的边，缺少匹配时追加。REMOVE 删除首个匹配项，缺少匹配时保留边集。构建或准备失败返回 false，原图保持有效，增量缓冲按调用方的实际结果管理。

该路径使用临时向量及全图重建，0.4ms 是固定输入和平台下的增量处理目标，计量同时记录容量、分配及峰值空间。多份正式关系的投影通过其事实映射及聚合政策组织所需增量。

---

## 3. 图拓扑广度优先 (BFS) 与最短路径搜索算法 (Topological Graph Search)

### 3.1 当前 BFS 入口及结果

`FindShortestRelationPath(graph, start_node, target_node, required_rel)` 返回 `PathSearchResult`，包含 16 个完整句柄的路径数组、实际长度、`found` 和 `capacity_exceeded`。

| 输入及结果 | 返回行为 |
|---|---|
| 无效或越界起终点 | 默认结果 |
| 有效且界内的相同起终点 | 单节点路径，该分支在图内代际匹配检查前处理 |
| 不同起终点 | 检查图内完整代际，再按所选类型执行搜索 |
| 正常找到路径 | 返回完整句柄序列、长度及 found=true |
| 搜索完成而无路径 | found=false、length=0、capacity_exceeded=false |
| 路径超过 16 节点或累计队列超过 1,024 节点 | found=false、length=0、capacity_exceeded=true |

每次调用使用自动父节点数组及队列，父节点容量按模板节点上限确定。宿主分别解释容量不足、合法无路径和实际输入错误，世界路径语义及保留查询按所选模型处理。

---

## 4. 宿主接入诊断与规则检查

| 类别 | 当前原生反馈 | 宿主及世界处理 |
|---|---|---|
| 图构建或增量准备失败 | 返回 false，原图保持有效 | 核对实际容量、输入句柄、代际、权重和分配结果，记录对应操作及恢复条件 |
| 越界、空行或无效偏移查询 | 返回空切片 | 按已验证输入和实际覆盖解释，所需诊断由获授权宿主交付 |
| 缺边及零权重 | 权重查询返回 0，通过存在查询区分 | 将存在状态及权重分别映射为对应查询结果 |
| 路径容量不足 | capacity_exceeded=true、found=false、length=0 | 返回实际容量及所需路径能力，按声明预算选择适配或重新请求 |
| 世界关系约束 | 一般有向环可由该 CSR 表达 | 树、装配及其他类型所需的无环或基数条件由世界定义，采用前通过对应规则检查 |

事实关闭、拓扑变更和世界采用按其映射及完整候选核对。宿主诊断关联实际布尔或路径结果及输入语境，正式事实查询按其稳定身份、修订和覆盖交付。

---

## 5. 测试用例与环境 (Conformance Test Fixtures)

### 5.1 真实双向 CSR 对称性与切片查询夹具 (Test Fixture: Bi-CSR Symmetry Invariants)
- **测试配置**：
  1. 插入关系边 `E0 --[OWNS_ITEM, weight=1.0]--> E42`；
  2. 插入关系边 `E1 --[OWNS_ITEM, weight=1.0]--> E42`；
- **断言门禁**：
  - `GetOutNeighborHandles(E0.index)` 返回切片精准包含 `E42`；
  - `GetInNeighborHandles(E42.index)` 返回切片精准包含 `E0` 与 `E1`；
  - 双向查询耗时均满足 $\mathcal{O}(1)$ 常数时间（$\le 20\,\text{ns}$），属性数据完全对称无损。

### 5.2 真实 100,000 节点 500,000 关系边全图遍历压测 (Test Fixture: 500k Edge Traversal Stress)
- **测试配置**：
  - 构造包含 100,000 实体、500,000 条真实关系的稠密关系图；
  - 执行单核全量出边线性扫描与连通性遍历；
- **断言门禁**：
  1. 500,000 条关系的单核全量扫描遍历总耗时严格 $\le 0.35\,\text{ms}$；
  2. 内存常驻占用严格 $\le 16.0\text{MB}$，零堆内存扩容，AddressSanitizer 检出内存泄漏恒等于 $0\,\text{Bytes}$。

### 5.3 真实拓扑 BFS 最短路径搜索夹具 (Test Fixture: BFS Shortest Path)
- **测试配置**：
  - 构建一条长度为 5 级的关系调用链：`A -> B -> C -> D -> E`；
  - 调用 `FindShortestRelationPath(A, E, REL_MEMBER_OF_FACTION)`；
- **断言门禁**：
  1. `PathSearchResult.found == true` 且 `length == 5`；
  2. 输出路径节点序列严格为 `[A, B, C, D, E]`，搜索耗时 $\le 15\,\mu\text{s}$。

按[对象及关系场景](../../docs/design/30-contrasting-world-specifications.md#24-对象生命周期与关系投影场景)核对多份同类事实、精确关闭、聚合映射和实际投影修订，容量目标按其真实配置测量。
