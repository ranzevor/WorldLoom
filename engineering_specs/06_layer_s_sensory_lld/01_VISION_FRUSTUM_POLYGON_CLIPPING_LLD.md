# [WorldLoom-SPEC-LLD-S01] Layer-S 视锥几何视域多边形裁剪与极坐标离散化详细设计说明书 (Vision Frustum Polygon Clipping & Polar Discretization - Low-Level Design)

> **文档唯一编号**：`WorldLoom-SPEC-LLD-S01`  
> **文档修订**：`v1.0.0`  
> **WorldLoom 设计依据**：`docs/design/10-sensory-layer.md`, `docs/design/02-five-layer-architecture.md`, `docs/design/09-character-and-agent-system.md`  
> **工程依赖**：`[Ref: WorldLoom-SPEC-REQ-001 §3 FR-S01]`, `[Ref: WorldLoom-SPEC-REQ-006 §1]`, `[Ref: WorldLoom-SPEC-REQ-008 §1.1, §2.1]`, `[Ref: WorldLoom-SPEC-ARCH-001 §1, §5]`, `[Ref: WorldLoom-SPEC-ICD-004 §1~§3]`, `[Ref: WorldLoom-SPEC-ICD-005 §1~§3]`  

---

## 1. 视锥几何视域多边形 (Vision Frustum) 极坐标代数模型 (Frustum Geometry & Polar Formalism)

### 1.1 扇形视锥几何形式化 (Frustum Formalism)
在 WorldLoom 引擎空间感知层（Layer-S），每个具有视觉感知能力的观察者（NPC / 怪物 / 玩家角色）维护基于极坐标的扇形视锥几何：

- **视锥几何参数元组**：$\mathcal{F} = \langle \mathbf{P}_{\text{eye}}, \theta_{\text{facing}}, \text{FOV}, R_{\text{near}}, R_{\text{max}} \rangle$
  - $\mathbf{P}_{\text{eye}} = (x_0, y_0)$：观察者视点二维世界坐标（$\text{m}$）；
  - $\theta_{\text{facing}} \in [-\pi, \pi]$：观察者当前朝向弧度角；
  - $\text{FOV} \in [\pi/6, \pi]$：水平视场角（默认 $120^\circ = 2.094\,\text{rad}$）；
  - $R_{\text{near}} = 0.5\,\text{m}$：近平面盲区距离；
  - $R_{\text{max}} = 50.0\,\text{m}$：最大有效视距。

- **多边形离散逼近**：扇形圆弧被离散化为 $N_{\text{arc}} = 8$ 个折线顶点，构成包含原点的凸 10 边形 $P_{\text{frustum}}$。

### 1.2 极坐标可见性与置信度衰减方程 (Visibility & Confidence Invariant)
对于处于位置 $\mathbf{P}_{\text{target}}$ 的目标物体，其相对距离 $d$ 与相对偏角 $\Delta \theta$：

$$d = \|\mathbf{P}_{\text{target}} - \mathbf{P}_{\text{eye}}\|, \quad \Delta \theta = |\text{AngleDiff}(\text{atan2}(y_t - y_0, x_t - x_0), \ \theta_{\text{facing}})|$$

- **几何可见性准则**：
  $$\text{Visible}(\mathbf{P}_{\text{target}}) \iff (R_{\text{near}} \le d \le R_{\text{max}}) \ \land \ (\Delta \theta \le \frac{\text{FOV}}{2}) \ \land \ (\text{No Occlusion})$$
- **视觉观测置信度衰减模型（Distance & Angle Quadratic Decay）**：
  $$Confidence(d, \Delta \theta) = \left( 1.0 - \left(\frac{d}{R_{\text{max}}}\right)^2 \right) \cdot \cos\left( \frac{\Delta \theta}{\text{FOV} / 2} \cdot \frac{\pi}{2} \right)$$

---

## 2. 障碍物阴影多边形裁剪算法 (Obstacle Shadow Polygon Clipping)

### 2.1 阴影体生成与 Sutherland-Hodgman 裁剪流水线 (Shadow Volume Pipeline)

```
[ 扇形视锥多边形 P_frustum ]
             │
             ▼ 空间 BVH 粗筛障碍物多边形 P_obs (如岩石、墙体)
[ 提取障碍物轮廓顶点 (V_left, V_right) ──► 沿视线方向投射至 R_max 构造梯形阴影体 Wedge_shadow ]
             │
             ▼ 多边形布尔差集算子: P_visible = P_frustum ⊖ Wedge_shadow
[ 最终有效可视多边形 (Visible Polygon Mesh) ] ──► 判定目标实体坐标是否在多边形内部
```

### 2.2 紧凑多边形点在多边形内部判定 (Point-In-Polygon Implementation)

```cpp
struct float2 { float x, y; };

struct FrustumQuery {
    float2   eye_pos;
    float    facing_rad;
    float    fov_rad;
    float    range_max;
};

// 极速点在凸多边形内跨积判定 (单次耗时 <= 4ns)
[[nodiscard]] inline bool IsPointInVisiblePolygon(
    const float2& p,
    std::span<const float2> poly_vertices
) noexcept {
    size_t n = poly_vertices.size();
    if (n < 3) return false;

    for (size_t i = 0; i < n; ++i) {
        const auto& a = poly_vertices[i];
        const auto& b = poly_vertices[(i + 1) % n];
        float cross = (b.x - a.x) * (p.y - a.y) - (b.y - a.y) * (p.x - a.x);
        if (cross < 0.0f) return false; // 在边外侧
    }
    return true;
}
```

---

## 3. 紧凑感知视锥数据结构与内存排布 (Frustum Memory Layout)

### 3.1 视锥结构体定义 (VisionFrustumPOD: 64 Bytes)

```cpp
#pragma pack(push, 1)
struct alignas(64) VisionFrustumPOD {
    uint32_t observer_handle_idx;        // 观察者实体槽位索引 (4B)
    uint32_t observer_handle_gen;        // 观察者实体代际验证 (4B)
    float    origin_pos[2];              // 视点二维世界坐标 (8B)
    float    facing_angle_rad;           // 朝向角 [-π, π] (4B)
    float    fov_rad;                    // 视场角 (4B)
    float    range_max;                  // 最大视距 (4B)
    uint8_t  vertex_count;               // 裁剪后可视多边形顶点数 (最大 8) (1B)
    uint8_t  flags;                      // 标志位 (0x01: BLINDED, 0x02: NIGHT_VISION) (1B)
    uint16_t reserved_padding;           // 对齐填充 (2B)
    std::array<float, 16> poly_vertices; // 8 个可视多边形顶点 2D 坐标 (X0,Y0, X1,Y1...) (32B)
};
#pragma pack(pop)
static_assert(sizeof(VisionFrustumPOD) == 64, "VisionFrustumPOD must be exactly 64 bytes");
static_assert(alignof(VisionFrustumPOD) == 64, "VisionFrustumPOD must have 64-byte alignment");
```

---

## 4. 视觉观测包生成与 Layer-N 认知图谱注入 (Observation Emission Pipeline)

- **感知事件组装**：
  当目标实体处于有效可视多边形内且距离在 $R_{\text{max}}$ 范围内时，Layer-S 输出 64 字节定长 `ObservationEventPDU`：
  - `observer_entity_id`: 观察者句柄；
  - `observed_entity_id`: 被观测实体句柄；
  - `relative_distance`: 相对物理距离；
  - `confidence`: 基于距离与夹角衰减的置信度 $c \in [0.0, 1.0]$；
  - `has_direct_los`: $1$（一手直视观测）；
  - `evidence_fact_id`: 关联的 Layer-K 物理事实 ID。

---

## 5. 错误矩阵、安全断言与边界守卫 (Error Matrix & Safety Bounds)

| 错误代码 (Spec 28) | 触发判定条件 | 发生子系统/算子 | 严重级别 | 系统降级与自愈策略 |
|---|---|---|---|---|
| `ERR_SENSORY_FRUSTUM_DEGENERATE` | 视场角 $\le 0$ 或最大视距 $\le 0$ | Layer-S / Geometry | P1 (High) | 自动将视锥重置为默认基准值（$120^\circ, 50.0\text{m}$）。 |
| `ERR_SENSORY_CLIPPING_OVERFLOW` | 裁剪输出多边形顶点数超过 8 个限制 | Layer-S / Clipper | P2 (Medium) | 聚合距离最近的相邻顶点，简化为 8 边形凸包。 |
| `ERR_SENSORY_INVALID_FOV_ANGLE` | 视场角超越 $[0, 2\pi]$ 合法范围 | Layer-S / Frustum | P1 (High) | 算子级 `std::clamp` 截断至合法区间。 |

---

## 6. 测试用例与环境 (Conformance Test Fixtures)

### 6.1 视锥后方与视野边缘盲区剔除测试夹具 (Test Fixture: Frustum Blind Area Invariant)
- **测试配置**：
  - 观察者位于 $(0, 0)$，朝向 $+X$ 轴（$\theta = 0$），$\text{FOV} = 90^\circ$，视距 $50.0\text{m}$；
  - 放置目标 $T_1$ 位于 $(0, -10.0)$（正后方）；
  - 放置目标 $T_2$ 位于 $(10.0, 15.0)$（夹角约 $56.3^\circ$，超出 $45^\circ$ 边界）；
- **断言门禁**：
  1. $T_1$ 与 $T_2$ 判定结果均为不可见（`Visible == false`）；
  2. 极坐标角度差判定耗时严格 $\le 5.0\,\text{ns}$。

### 6.2 障碍物几何阴影区盲区遮蔽测试夹具 (Test Fixture: Shadow Wedge Occlusion)
- **测试配置**：
  - 观察者前方 $10.0\text{m}$ 处布置一面长 $4.0\text{m}$ 的不透光石墙；
  - 放置目标 $T_{\text{hidden}}$ 位于石墙正后方 $15.0\text{m}$ 处；
- **断言门禁**：
  1. 视锥多边形裁剪成功生成阴影楔形盲区，目标 $T_{\text{hidden}}$ 判定为不可见；
  2. 移除石墙后当前帧立刻恢复可见并生成置信度 $c \ge 0.85$ 的观测包。

### 6.3 2,000 智能体视锥并发裁剪压测门禁 (Test Fixture: 2000 Frustums Clipping Stress)
- **测试配置**：
  - 2,000 个活跃智能体并发进行视锥多边形生成、障碍物裁剪及全场景可见性判定；
- **断言门禁**：
  1. 2,000 个视锥单帧全量裁剪总耗时严格 $\le 0.45\,\text{ms}$（单核耗时）；
  2. 物理内存常驻稳定在 $\le 2.0\text{MB}$，AddressSanitizer 检出内存泄漏恒等于 $0\,\text{Bytes}$。
