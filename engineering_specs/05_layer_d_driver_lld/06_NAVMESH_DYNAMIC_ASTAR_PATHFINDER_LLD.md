# [WorldLoom-SPEC-LLD-D06] Layer-D 动态 NavMesh 多边形漏斗算法与分层 A* 寻路求解器详细设计说明书 (Dynamic NavMesh Funnel & Hierarchical A* Pathfinder - Low-Level Design)

> **文档唯一编号**：`WorldLoom-SPEC-LLD-D06`  
> **文档修订**：`v1.0.0`  
> **WorldLoom 设计依据**：`docs/design/07-driver-algorithm-framework.md`, `docs/design/02-five-layer-architecture.md`, `docs/design/06-runtime-scheduler.md`  
> **工程依赖**：`[Ref: WorldLoom-SPEC-REQ-001 §3 FR-D05]`, `[Ref: WorldLoom-SPEC-REQ-005 §4]`, `[Ref: WorldLoom-SPEC-REQ-008 §1.1, §2.1]`, `[Ref: WorldLoom-SPEC-ARCH-001 §1, §5]`, `[Ref: WorldLoom-SPEC-ICD-003 §1~§4]`, `[Ref: WorldLoom-SPEC-LLD-D01 §1~§3]`  

---

## 1. 层次化导航网格 (HPA*) 拓扑与动态多边形表示 (NavMesh Poly Topology & HPA*)

### 1.1 分层网格拓扑体系 (Hierarchical Topology Hierarchy)
为了在 $1024\text{m} \times 1024\text{m}$ 宏大世界中支持 2,000+ 智能体同时高频寻路并杜绝单帧耗时爆炸，Layer-D 导航引擎采用双层分层寻路架构（HPA*）：

```
[ L1 宏观抽象聚类图 (Cluster Graph) ] ──► 空间划分为 16 x 16 个 64m x 64m 聚类区块，节点为边界过渡 Portal
                    │
                    ▼ (两阶段搜索: 先 L1 宏观骨架，再下沉局部 L0)
[ L0 细粒度凸多边形网格 (Convex Poly Mesh) ] ──► 约束 Delaunay 三角网格 (CDT)，共享边维护邻接索引与通行标记
                    │
                    ▼ (动态障碍物局部打洞: 2D 凸多边形布尔多边形差分)
[ 动态剔除障碍孔洞 (Dynamic Carved Holes) ] ──► 局部多边形拆分与 EDGE_BLOCKED 标记
```

---

## 2. 分层 A* 搜索与多边形漏斗拐角拉直算法 (Hierarchical A* & String Pulling Funnel)

### 2.1 Simple Stupid Funnel Algorithm (SSFA) 形式化几何模型
在穿过凸多边形通道（Polygon Corridor）的一系列共享边门（Portals: $\mathbf{L}_i, \mathbf{R}_i$）时，漏斗算法维护左右两边界限向量：

$$\mathbf{D}_{\text{left}} = \mathbf{L}_i - \mathbf{Apex}, \quad \mathbf{D}_{\text{right}} = \mathbf{R}_i - \mathbf{Apex}$$

- **漏斗收窄与拐角固化准则**：
  1. 推进到新 Portal $(\mathbf{L}_{k+1}, \mathbf{R}_{k+1})$；
  2. 若 $\mathbf{L}_{k+1}$ 处于当前漏斗内侧（$\mathbf{L}_{k+1} \times \mathbf{D}_{\text{left}} < 0$），收窄左漏斗 $\mathbf{L} \leftarrow \mathbf{L}_{k+1}$；
  3. 若 $\mathbf{L}_{k+1}$ 越过右漏斗边界（$\mathbf{L}_{k+1} \times \mathbf{D}_{\text{right}} > 0$），固化当前右顶点 $\mathbf{R}$ 为路径拐角折点（Waypoint），重置 Apex $\leftarrow \mathbf{R}$；
  4. 对称处理右顶点 $\mathbf{R}_{k+1}$。

### 2.2 漏斗拉直 C++20 无堆分配实现 (Zero-Heap Funnel Implementation)

```cpp
struct PortalEdge {
    float left[2];
    float right[2];
};

struct WaypointPath {
    std::array<float2, 32> waypoints{};
    uint32_t total_count = 0;
    float    path_length = 0.0f;
};

[[nodiscard]] inline float Cross2D(const float2& a, const float2& b) noexcept {
    return a.x * b.y - a.y * b.x;
}

[[nodiscard]] WaypointPath StringPullFunnel(
    const float2& start_pos,
    const float2& end_pos,
    std::span<const PortalEdge> portals
) noexcept {
    WaypointPath path;
    path.waypoints[path.total_count++] = start_pos;

    float2 apex = start_pos;
    float2 left = start_pos;
    float2 right = start_pos;
    uint32_t left_idx = 0;
    uint32_t right_idx = 0;

    for (uint32_t i = 0; i < portals.size(); ++i) {
        float2 p_left{portals[i].left[0], portals[i].left[1]};
        float2 p_right{portals[i].right[0], portals[i].right[1]};

        // 处理右边界更新
        if (Cross2D(right - apex, p_right - apex) <= 0.0f) {
            if (apex == right || Cross2D(left - apex, p_right - apex) > 0.0f) {
                right = p_right;
                right_idx = i;
            } else {
                // 越过左边界: 拐角产生
                path.waypoints[path.total_count++] = left;
                apex = left;
                right = apex;
                left = apex;
                i = left_idx;
                continue;
            }
        }

        // 处理左边界更新
        if (Cross2D(left - apex, p_left - apex) >= 0.0f) {
            if (apex == left || Cross2D(right - apex, p_left - apex) < 0.0f) {
                left = p_left;
                left_idx = i;
            } else {
                // 越过右边界: 拐角产生
                path.waypoints[path.total_count++] = right;
                apex = right;
                left = apex;
                right = apex;
                i = right_idx;
                continue;
            }
        }
    }

    path.waypoints[path.total_count++] = end_pos;
    return path;
}
```

---

## 3. 紧凑 NavMesh 数据结构与内存排布 (NavMesh Memory Layout)

### 3.1 凸多边形结构体 (NavMeshPolygonPOD: 64 Bytes)

```cpp
#pragma pack(push, 1)
struct alignas(64) NavMeshPolygonPOD {
    uint32_t poly_id;                    // 多边形唯一编号 (4B)
    uint8_t  vertex_count;               // 顶点数 (3 ~ 6) (1B)
    uint8_t  cluster_id;                 // 所属 L1 宏观聚类区块 ID (1B)
    uint16_t flags;                      // 标志位 (0x01: WALKABLE, 0x02: WATER, 0x04: BLOCKED) (2B)
    std::array<uint16_t, 6> vertex_indices; // 关联的顶点数组索引 (12B)
    std::array<uint32_t, 6> neighbor_poly_ids; // 6 条共享边的相邻多边形编号 (24B)
    float    centroid[2];                // 质心 2D 坐标 (8B)
    uint8_t  reserved_padding[12];       // 严格填充补齐至 64 字节 (12B)
};
#pragma pack(pop)
static_assert(sizeof(NavMeshPolygonPOD) == 64, "NavMeshPolygonPOD must be exactly 64 bytes");
static_assert(alignof(NavMeshPolygonPOD) == 64, "NavMeshPolygonPOD must have 64-byte alignment");
```

---

## 4. 实体路径跟踪与期望速度 PatchSet 输出 (Path Following & Velocity PatchSet)

- **拐角路标点逼近与切换**：
  智能体依据当前空间坐标 $\mathbf{P}_{\text{curr}}$ 计算逼近当前路标 $\mathbf{W}_k$ 的距离；当 $\|\mathbf{P}_{\text{curr}} - \mathbf{W}_k\| \le 0.5\text{m}$ 时，自动切换逼近下一个路标点 $\mathbf{W}_{k+1}$；
- **期望转向力与补丁生成**：
  $$\mathbf{v}_{\text{desired}} = \text{Normalize}(\mathbf{W}_{k+1} - \mathbf{P}_{\text{curr}}) \cdot v_{\text{max}}$$
  向 `BufferedPatchSet` 输出速度线性调整原子补丁：  
  `ADD_SCALAR`: $\mathbf{v}_{\text{linear}} += (\mathbf{v}_{\text{desired}} - \mathbf{v}_{\text{curr}}) \cdot 10.0 \cdot \Delta t$。

---

## 5. 错误矩阵、安全断言与边界守卫 (Error Matrix & Safety Bounds)

| 错误代码 (Spec 28) | 触发判定条件 | 发生子系统/算子 | 严重级别 | 系统降级与自愈策略 |
|---|---|---|---|---|
| `ERR_NAVMESH_PATH_NOT_FOUND` | 起点与终点位于不连通的孤岛多边形 | Layer-D / HPA* | P2 (Medium) | 搜索失败，返回最近可达有效多边形质心。 |
| `ERR_NAVMESH_START_OUT_OF_BOUNDS` | 起点坐标处于全图可通行多边形之外 | Layer-D / NavMesh | P1 (High) | 沿垂直射线投影至最近的合法 NavMesh 表面。 |
| `ERR_NAVMESH_FUNNEL_DEGENERATE` | Portal 门宽退化为 0（零宽度线段） | Layer-D / Funnel | P1 (High) | 自动将 Apex 推进至退化重合点，重置漏斗。 |

---

## 6. 测试用例与环境 (Conformance Test Fixtures)

### 6.1 经典 U 型障碍与 Funnel 漏斗拐角拉直测试夹具 (Test Fixture: U-Shape Funnel String-Pulling)
- **测试配置**：
  - 场景布置 U 型墙体障碍，起点位于 U 型底部，终点位于 U 型开口外侧；
  - 运行 HPA* 搜索多边形通道并执行 `StringPullFunnel()`；
- **断言门禁**：
  1. 漏斗拉直生成的路径折线长度比原始通道多边形质心连线缩短 $\ge 25.0\%$；
  2. 路径严格贴合障碍物外凸拐角，无穿透墙体相交。

### 6.2 动态障碍物实时打洞与重新寻路夹具 (Test Fixture: Dynamic Carving Replanning)
- **测试配置**：
  - 路径中途动态生成一个 $4\text{m} \times 4\text{m}$ 的静态障碍刚体；
  - 触发 NavMesh 局部布尔多边形差分打洞；
- **断言门禁**：
  1. 原多边形被实时拆分为 4 个环绕子多边形，相交边置为 `BLOCKED`；
  2. 智能体在当前帧 $\le 0.05\,\text{ms}$ 内完成局部重寻路绕开障碍。

### 6.3 2,000 智能体并发 HPA* 寻路压测门禁 (Test Fixture: 2000 Agents Pathfinding Stress)
- **测试配置**：
  - 2,000 个智能体在 $1024\text{m} \times 1024\text{m}$ 地图上并发发起长距离跨区域寻路（平均跨越 8 个宏观聚类）；
- **断言门禁**：
  1. 2,000 次长距离寻路与漏斗拉直总耗时严格 $\le 0.70\,\text{ms}$（单核耗时）；
  2. 物理内存常驻稳定在 $\le 8.0\text{MB}$，零动态堆内存分配，AddressSanitizer 检出内存泄漏恒等于 $0\,\text{Bytes}$。
