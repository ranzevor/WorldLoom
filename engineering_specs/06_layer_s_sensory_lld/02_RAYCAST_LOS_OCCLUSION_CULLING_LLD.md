# [WorldLoom-SPEC-LLD-S02] Layer-S 视线遮挡 (LOS) BVH 射线求交与浓烟雾障透光衰减详细设计说明书 (Raycast LOS Occlusion & Smoke Attenuation - Low-Level Design)

> **文档唯一编号**：`WorldLoom-SPEC-LLD-S02`  
> **文档修订**：`v1.0.0`  
> **WorldLoom 设计依据**：`docs/design/10-sensory-layer.md`, `docs/design/07-driver-algorithm-framework.md`, `docs/design/02-five-layer-architecture.md`  
> **工程依赖**：`[Ref: WorldLoom-SPEC-REQ-001 §3 FR-S02]`, `[Ref: WorldLoom-SPEC-REQ-006 §2]`, `[Ref: WorldLoom-SPEC-REQ-008 §1.1, §2.1]`, `[Ref: WorldLoom-SPEC-ARCH-001 §1, §5]`, `[Ref: WorldLoom-SPEC-ICD-004 §1~§3]`, `[Ref: WorldLoom-SPEC-ICD-005 §1~§3]`, `[Ref: WorldLoom-SPEC-LLD-S01 §1~§4]`  

---

## 1. 视线遮挡 (LOS) 物理模型与光学消光透光率积分 (Optical Extinction & Beer-Lambert Law)

### 1.1 连续介质与刚体混合光学消光模型 (Hybrid Extinction Formalism)
在 WorldLoom 引擎空间感知层（Layer-S），视线可见性（Line-of-Sight, LOS）不仅包含不透明刚体（墙壁、岩石）的离散布尔遮挡，还包含对连续半透明介质（野火浓烟、大雾、雨幕）的光学消光衰减模拟。从观察者位置 $\mathbf{x}_A$ 到目标位置 $\mathbf{x}_B$ 的视线透光率 $\tau(\mathbf{x}_A, \mathbf{x}_B) \in [0.0, 1.0]$ 形式化遵循比尔-朗伯定律（Beer-Lambert Law）：

$$\tau(\mathbf{x}_A, \mathbf{x}_B) = \mathbb{I}(\text{No Solid Hit}) \cdot \exp\left( -\int_0^D \kappa(\mathbf{x}(s)) \, ds \right)$$

- **物理参数与常量定义**：
  - $D = \|\mathbf{x}_B - \mathbf{x}_A\|$：视线线段总长度（$\text{m}$）；
  - $\mathbf{x}(s) = \mathbf{x}_A + s \cdot \hat{\mathbf{d}}$：视线光线参数化轨迹，$\hat{\mathbf{d}}$ 为单位方向向量；
  - $\kappa(\mathbf{x}) = \kappa_{\text{smoke}}(\mathbf{x}) + \kappa_{\text{fog}}(\mathbf{x}) + \kappa_{\text{foliage}}(\mathbf{x})$：空间局部光学消光系数（$\text{m}^{-1}$）；
  - $\tau_{\text{threshold}} = 0.05$（$5\%$）：视线遮蔽极限阈值，当 $\tau < 0.05$ 时，判定视线完全被浓烟遮蔽阻断（`has_direct_los = 0`）。

```
[ 观察者 Eye (x_A) ] ───(射线通过稀薄烟雾)───► [ 浓烟燃烧区 κ=0.8 ] ───(透光率衰减至 2%)───► [ 目标 Target (x_B) ]
         │                                               │                                          │
         ▼                                               ▼                                          ▼
   τ = 1.0 (清晰)                                  τ = 0.35 (模糊)                            τ = 0.02 < 0.05 (完全遮蔽不可见)
```

---

## 2. SAH BVH 刚体射线求交与 Slab 算法 (SAH BVH Ray Tracing Pipeline)

### 2.1 Kay-Kajiya AABB 射线相交判定算子 (Slab Method)

```cpp
struct Ray2D {
    float origin[2];
    float dir[2];
    float inv_dir[2]; // 预先计算 1.0f / dir 消除除法指令
    float max_dist;
};

struct AABB2D {
    float min_pt[2];
    float max_pt[2];
};

// 极速 Slab AABB 射线求交算子 (单次耗时 <= 6ns, IEEE 754 无除以零异常)
[[nodiscard]] inline bool RayIntersectAABB(
    const Ray2D& ray,
    const AABB2D& aabb,
    float& out_t_near
) noexcept {
    float tx1 = (aabb.min_pt[0] - ray.origin[0]) * ray.inv_dir[0];
    float tx2 = (aabb.max_pt[0] - ray.origin[0]) * ray.inv_dir[0];
    float tmin = std::min(tx1, tx2);
    float tmax = std::max(tx1, tx2);

    float ty1 = (aabb.min_pt[1] - ray.origin[1]) * ray.inv_dir[1];
    float ty2 = (aabb.max_pt[1] - ray.origin[1]) * ray.inv_dir[1];
    tmin = std::max(tmin, std::min(ty1, ty2));
    tmax = std::min(tmax, std::max(ty1, ty2));

    if (tmax >= std::max(0.0f, tmin) && tmin <= ray.max_dist) {
        out_t_near = tmin;
        return true;
    }
    return false;
}
```

---

## 3. 元胞网格 Amanatides-Woo 快速 DDA 光线步进算法 (Fast DDA Ray Marching)

### 3.1 DDA 光学消光线积分实现 (DDA Line Integral Implementation)

```cpp
[[nodiscard]] float RayMarchCellularSmokeExtinction(
    const float2& start_pos,
    const float2& end_pos,
    const CellularStatePOD* smoke_grid, // 1024 x 1024 元胞场
    float max_dist
) noexcept {
    constexpr int32_t W = 1024;
    float dx = end_pos.x - start_pos.x;
    float dy = end_pos.y - start_pos.y;
    float dist = std::sqrt(dx * dx + dy * dy);
    if (dist < 1e-5f) return 1.0f; // 起点终点重合

    float dir_x = dx / dist;
    float dir_y = dy / dist;

    int32_t current_x = static_cast<int32_t>(std::floor(start_pos.x));
    int32_t current_y = static_cast<int32_t>(std::floor(start_pos.y));
    int32_t end_cell_x = static_cast<int32_t>(std::floor(end_pos.x));
    int32_t end_cell_y = static_cast<int32_t>(std::floor(end_pos.y));

    int32_t step_x = (dir_x >= 0.0f) ? 1 : -1;
    int32_t step_y = (dir_y >= 0.0f) ? 1 : -1;

    float t_delta_x = (dir_x != 0.0f) ? std::abs(1.0f / dir_x) : 1e9f;
    float t_delta_y = (dir_y != 0.0f) ? std::abs(1.0f / dir_y) : 1e9f;

    float t_max_x = (dir_x >= 0.0f) ? (current_x + 1.0f - start_pos.x) * t_delta_x : (start_pos.x - current_x) * t_delta_x;
    float t_max_y = (dir_y >= 0.0f) ? (current_y + 1.0f - start_pos.y) * t_delta_y : (start_pos.y - current_y) * t_delta_y;

    float optical_depth = 0.0f;
    float current_t = 0.0f;

    while (current_t < dist) {
        if (current_x >= 0 && current_x < W && current_y >= 0 && current_y < W) {
            const auto& cell = smoke_grid[current_y * W + current_x];
            // 若该元胞处于剧烈燃烧状态，提取烟雾浓度 (消光系数 κ)
            if (cell.burn_flags == 2) {
                float kappa = 0.45f * (static_cast<float>(cell.fuel_biomass) * 0.1f);
                optical_depth += kappa * 1.0f; // 单网格 1.0m 穿透线段

                // 提前终止优化: 透光率低于 1% 时立即返回阻断
                if (optical_depth >= 4.605f) { // exp(-4.605) ≈ 0.01
                    return 0.0f;
                }
            }
        }

        if (current_x == end_cell_x && current_y == end_cell_y) break;

        if (t_max_x < t_max_y) {
            current_t = t_max_x;
            t_max_x += t_delta_x;
            current_x += step_x;
        } else {
            current_t = t_max_y;
            t_max_y += t_delta_y;
            current_y += step_y;
        }
    }

    return std::exp(-optical_depth);
}
```

---

## 4. 紧凑数据结构与内存布局 (Compact Memory Layout & State Vectors)

### 4.1 LOS 射线查询与结果结构体 (RaycastLOS Structures: 32 Bytes each)

```cpp
#pragma pack(push, 1)
struct alignas(32) RaycastLOSQueryPOD {
    float    origin[2];                  // 射线起始坐标 (8B)
    float    target[2];                  // 目标终止坐标 (8B)
    uint32_t observer_entity_idx;        // 观察者实体索引 (4B)
    uint32_t target_entity_idx;          // 目标实体索引 (4B)
    float    max_distance;               // 最大探测距离 (4B)
    uint16_t flags;                      // 标志位 (0x01: IGNORE_SMOKE) (2B)
    uint16_t reserved_padding;           // 严格对齐填充 (2B)
};
static_assert(sizeof(RaycastLOSQueryPOD) == 32, "RaycastLOSQueryPOD must be 32 bytes");

struct alignas(32) RaycastLOSResultPOD {
    uint8_t  has_direct_los;             // 是否具备直视视线 (1: 是, 0: 遮挡) (1B)
    uint8_t  blocking_geometry_type;     // 遮挡物类型 (0: NONE, 1: SOLID, 2: SMOKE) (1B)
    uint16_t reserved_flags;             // 标志位 (2B)
    float    transmittance;              // 最终透光率 τ ∈ [0.0, 1.0] (4B)
    float    first_hit_distance;         // 首个遮挡物碰撞距离 (4B)
    uint32_t blocking_entity_idx;        // 遮挡刚体实体索引 (4B)
    float    accumulated_optical_depth;  // 累积烟雾光学厚度 (4B)
    uint8_t  reserved_padding[12];       // 严格填充补齐至 32 字节 (12B)
};
static_assert(sizeof(RaycastLOSResultPOD) == 32, "RaycastLOSResultPOD must be 32 bytes");
#pragma pack(pop)
```

---

## 5. 错误矩阵、安全断言与边界守卫 (Error Matrix & Safety Bounds)

| 错误代码 (Spec 28) | 触发判定条件 | 发生子系统/算子 | 严重级别 | 系统降级与自愈策略 |
|---|---|---|---|---|
| `ERR_LOS_RAY_ORIGIN_TARGET_COINCIDENT` | 射线起点与终点距离 $< 10^{-5}\text{m}$ | Layer-S / Raycast | P2 (Medium) | 算子级直通返回 $\tau = 1.0, \text{has\_los} = 1$。 |
| `ERR_LOS_DDA_STEP_OVERFLOW` | DDA 步进次数超过 2,048 次上限 | Layer-S / DDA | P1 (High) | 强制终止步进并返回当前累积透光率，防止死循环。 |
| `ERR_LOS_TRANSMITTANCE_NAN_INF` | 透光率指数积分产生 NaN/Inf 浮点异常 | Layer-S / Extinction | P0 (Critical) | 强制重置 $\tau = 0.0$ 并记录数值计算告警。 |

---

## 6. 测试用例与环境 (Conformance Test Fixtures)

### 6.1 刚体 AABB 遮挡与擦边掠射测试夹具 (Test Fixture: AABB Slab Occlusion)
- **测试配置**：
  - 在 $(10.0, 0.0)$ 放置尺寸 $2.0\text{m} \times 2.0\text{m}$ 的静态刚体 AABB；
  - 射线 1: 起点 $(0,0)$，终点 $(20, 0)$（穿过正中心）；
  - 射线 2: 起点 $(0,0)$，终点 $(20, 1.0001)$（擦边掠过）；
- **断言门禁**：
  1. 射线 1 判定 `has_direct_los == 0`，`first_hit_distance == 9.0m`；
  2. 射线 2 判定 `has_direct_los == 1`，`transmittance == 1.0`；
  3. 单次 Slab 求交耗时严格 $\le 6.0\,\text{ns}$。

### 6.2 1024×1024 浓烟元胞场 DDA 透光率衰减夹具 (Test Fixture: Smoke DDA Attenuation)
- **测试配置**：
  - 视线穿过厚度 $10.0\text{m}$ 的野火燃烧浓烟区（平均消光系数 $\kappa = 0.45\,\text{m}^{-1}$）；
- **断言门禁**：
  1. 理论透光率 $\tau = \exp(-0.45 \times 10) = \exp(-4.5) \approx 0.0111$；
  2. DDA 积分输出 $\tau \le 0.012 < \tau_{\text{thresh}} (0.05)$，判定 `has_direct_los == 0`（完全遮蔽）；
  3. DDA 光线步进耗时严格 $\le 20.0\,\text{ns}$。

### 6.3 10,000 条并发 LOS 射线检测压测门禁 (Test Fixture: 10k LOS Raycast Stress)
- **测试配置**：
  - 单帧并发执行 10,000 条混合刚体与浓烟场的长距离（$50\text{m}$）LOS 射线判定；
- **断言门禁**：
  1. 10,000 条射线全量求交与 DDA 积分总耗时严格 $\le 0.40\,\text{ms}$（单核耗时）；
  2. 物理内存常驻稳定在 $\le 4.0\text{MB}$，AddressSanitizer 检出内存泄漏恒等于 $0\,\text{Bytes}$。
