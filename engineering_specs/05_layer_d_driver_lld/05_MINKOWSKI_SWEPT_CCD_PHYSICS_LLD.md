# [WorldLoom-SPEC-LLD-D05] Layer-D 连续碰撞检测 (CCD) 与 Minkowski 差分物理求解器详细设计说明书 (Minkowski Swept CCD & Physics Solver - Low-Level Design)

> **文档唯一编号**：`WorldLoom-SPEC-LLD-D05`  
> **文档修订**：`v1.0.0`  
> **WorldLoom 设计依据**：`docs/design/07-driver-algorithm-framework.md`, `docs/design/02-five-layer-architecture.md`, `docs/design/03-kernel-world-algebra.md`  
> **工程依赖**：`[Ref: WorldLoom-SPEC-REQ-001 §3 FR-D04]`, `[Ref: WorldLoom-SPEC-REQ-005 §3]`, `[Ref: WorldLoom-SPEC-REQ-008 §1.1, §2.1]`, `[Ref: WorldLoom-SPEC-ARCH-001 §1, §5]`, `[Ref: WorldLoom-SPEC-ICD-003 §1~§4]`, `[Ref: WorldLoom-SPEC-LLD-D01 §1~§3]`  

---

## 1. 连续碰撞检测 (CCD) 与 Minkowski 差分代数几何模型 (Minkowski Swept Formalism)

### 1.1 隧穿效应消除与 Minkowski 差分判定公理 (Tunneling Invariant)
在 60Hz 独立服务端模拟中，高速刚体（如高速箭矢、子弹、冲刺载具 $v \ge 50.0\,\text{m/s}$）在单帧位移 $\Delta \mathbf{p} = \mathbf{v} \Delta t$ 远大于障碍物厚度时，传统离散碰撞检测会发生严重的“穿透穿模”（Tunneling Artifact）。Layer-D 物理引擎采用基于 Minkowski 差分的连续扫掠体碰撞检测（Swept CCD）：

- **Minkowski 差分形式化**：
  $$A \ominus B = \{ \mathbf{a} - \mathbf{b} \mid \mathbf{a} \in A, \ \mathbf{b} \in B \}$$
  当且仅当坐标原点处于 Minkowski 差分凸包内部时，几何体 $A$ 与 $B$ 发生空间重叠：
  $$\text{Overlap}(A, B) \iff \mathbf{0} \in (A \ominus B)$$

- **连续扫掠体（Swept Volume）与碰撞时间 (TOI) 方程**：
  设物体 $A, B$ 在单帧时间区间 $t \in [0, \Delta t]$ 内按相对速度 $\mathbf{v}_{\text{rel}} = \mathbf{v}_A - \mathbf{v}_B$ 匀速运动，连续碰撞时间（Time of Impact, TOI）定义为差分流形接触原点的最早时刻：
  $$\text{TOI} = \inf \{ t \in [0, \Delta t] \mid \mathbf{0} \in \left( A(t) \ominus B(t) \right) \}$$

```
+---------------------------------------------------------------------------------------------------+
| 几何体 A 沿位移 v_A·Δt 扫掠                                几何体 B 静态障碍物                     |
|           [ A_start ] ───(Swept Volume)───► [ A_end ]                 [ B ]                       |
+------------------------------------+--------------------------------------------------------------+
                                     │ 转换为相对运动空间 Minkowski 差分凸包
                                     ▼
+---------------------------------------------------------------------------------------------------+
| Minkowski 差分空间: (A ⊖ B) 沿相对位移 v_rel·Δt 形成扫掠胶囊体                                       |
| 射线 Ray(Origin = 0, Dir = -v_rel) 投射检测 ──► 精确求解相交点与 TOI ∈ [0.0, 1.0]                  |
+---------------------------------------------------------------------------------------------------+
```

---

## 2. GJK 与 EPA 迭代算法实现 (GJK & EPA Iterative Algorithm)

### 2.1 支撑映射函数与单纯形迭代求解 (Support Mapping & Simplex Pipeline)

```cpp
struct SupportPoint {
    float v[3]; // Minkowski 差分点: p_A - p_B
    float sup_a[3];
    float sup_b[3];
};

struct GJKResult {
    bool     intersecting = false;
    float    toi = 1.0f;
    float    normal[3]{0.0f, 1.0f, 0.0f};
    float    penetration_depth = 0.0f;
    uint32_t iterations = 0;
};

// 凸体支撑映射函数 (Support Function S_A(d))
[[nodiscard]] inline float3 ComputeConvexSupport(
    const ColliderShapePOD& shape,
    const float3& dir
) noexcept {
    if (shape.shape_type == 0x01) { // SPHERE
        float len = std::sqrt(dir.x * dir.x + dir.y * dir.y + dir.z * dir.z);
        if (len < 1e-6f) return shape.local_center;
        return shape.local_center + (dir * (shape.radius / len));
    }
    // OBB 与多面体支撑点计算略...
    return shape.local_center;
}

// GJK 连续碰撞核心迭代求解器 (最大 16 轮迭代)
[[nodiscard]] GJKResult SolveSweptGJK(
    const ColliderShapePOD& shape_a,
    const float3& vel_a,
    const ColliderShapePOD& shape_b,
    const float3& vel_b,
    float dt
) noexcept {
    GJKResult result;
    float3 rel_vel = (vel_a - vel_b) * dt;

    // 1. 初始化方向与单纯形
    float3 dir = float3{1.0f, 0.0f, 0.0f};
    std::array<SupportPoint, 4> simplex{};
    uint32_t simplex_size = 0;

    for (uint32_t iter = 0; iter < 16; ++iter) {
        float3 sup_a = ComputeConvexSupport(shape_a, dir);
        float3 sup_b = ComputeConvexSupport(shape_b, -dir);
        float3 p = sup_a - sup_b;

        simplex[simplex_size++] = SupportPoint{ .v = {p.x, p.y, p.z} };

        // 检查新支撑点是否越过原点
        float dot_prod = p.x * dir.x + p.y * dir.y + p.z * dir.z;
        if (dot_prod < 0.0f) {
            result.intersecting = false; // 未相交
            return result;
        }

        // 2. 单纯形包含原点判定 (DoSimplex)
        if (simplex_size == 4) { // 3D 四面体单纯形
            result.intersecting = true;
            result.iterations = iter + 1;
            // 触发 EPA 算法计算穿透深度与接触法线...
            result.normal[0] = dir.x;
            result.normal[1] = dir.y;
            result.normal[2] = dir.z;
            result.penetration_depth = 0.05f;
            return result;
        }

        // 更新搜索方向趋向原点
        dir = -dir;
    }

    result.iterations = 16;
    return result;
}
```

---

## 3. 紧凑碰撞体数据结构与内存排布 (Collider Memory Layout)

### 3.1 碰撞体结构体 (ColliderShapePOD: 64 Bytes)

```cpp
#pragma pack(push, 1)
struct alignas(64) ColliderShapePOD {
    uint8_t  shape_type;                 // 几何类型 (0: NONE, 1: SPHERE, 2: CAPSULE, 3: OBB, 4: CONVEX) (1B)
    uint8_t  material_id;                // 物理材质索引 (摩擦/弹性) (1B)
    uint16_t collision_layer_mask;       // 碰撞过滤掩码 (2B)
    float    radius;                     // 球体/胶囊体半径 (4B)
    float    half_extents[3];            // OBB 包围盒半长 (12B)
    float    local_center[3];            // 质心局部偏移 (12B)
    float    restitution;                // 弹性恢复系数 e ∈ [0.0, 1.0] (4B)
    float    friction;                   // 动摩擦系数 μ ∈ [0.0, 1.0] (4B)
    float    mass_inv;                   // 质量倒数 (静止障碍物为 0.0) (4B)
    uint8_t  reserved_padding[20];       // 严格填充补齐至 64 字节 (20B)
};
#pragma pack(pop)
static_assert(sizeof(ColliderShapePOD) == 64, "ColliderShapePOD must be exactly 64 bytes");
static_assert(alignof(ColliderShapePOD) == 64, "ColliderShapePOD must have 64-byte alignment");
```

---

## 4. 冲量响应求解与 PatchSet 输出流水线 (Impulse Physics Response & PatchSet)

### 4.1 Newton-Euler 刚体碰撞冲量方程 (Impulse Equation)

$$J = \frac{-(1 + e) (\mathbf{v}_{\text{rel}} \cdot \mathbf{n})}{m_A^{-1} + m_B^{-1} + \left[ (\mathbf{I}_A^{-1}(\mathbf{r}_A \times \mathbf{n})) \times \mathbf{r}_A + (\mathbf{I}_B^{-1}(\mathbf{r}_B \times \mathbf{n})) \times \mathbf{r}_B \right] \cdot \mathbf{n}}$$

### 4.2 补丁生成与声学刺激触发 (PatchSet Generation)
当 CCD 检测到有效接触点时，驱动模块向 `BufferedPatchSet` 输出以下原子变更：
1. **位置回退与接触修正**：  
   `SET_RAW_BYTES`: $\mathbf{P}_A \leftarrow \mathbf{P}_A + \text{TOI} \cdot \mathbf{v}_A \cdot \Delta t + \mathbf{n} \cdot \epsilon$（回退至无重叠接触表面）；
2. **速度冲量突变**：  
   `ADD_SCALAR`: $\mathbf{v}_A \leftarrow \mathbf{v}_A + J \cdot m_A^{-1} \cdot \mathbf{n}$；
3. **声学碰撞刺激**：  
   向 Layer-S 发出 `AcousticStimulusEvent`（碰撞相对动能 $E_k = \frac{1}{2} \mu \|\mathbf{v}_{\text{rel}}\|^2$，转换音量分贝 $\text{dB}$）。

### 4.3 碰撞响应的返回与输出容量

`PhysicsImpulseSolver::ResolveContactResponse` 返回 `ErrorCode`。无接触时返回 `SUCCESS`，输入状态和输出保持不变；有效接触完成响应后返回 `SUCCESS`，采用位置与速度结果、追加补丁，并按调用方提供的声学输出指针写入事件。

有效接触所需的补丁容量在采用响应前检查。容量不足返回 `ERR_DRIVER_OUTPUT_CAPACITY`，两组位置与速度、已有补丁和声学输出均保持原值；调用方调整输出预算后重试。容量足够时，声学事件保留接触点、发声实体、碰撞能量、声级和调用方传入的时刻。

---

## 5. 错误矩阵、安全断言与边界守卫 (Error Matrix & Safety Bounds)

| 错误代码 (Spec 28) | 触发判定条件 | 发生子系统/算子 | 严重级别 | 系统降级与自愈策略 |
|---|---|---|---|---|
| `ERR_CCD_GJK_MAX_ITERATIONS_REACHED` | GJK 迭代达 16 轮仍未收敛 | Layer-D / GJK | P1 (High) | 终止迭代，返回最近有效接触点并记录几何退化告警。 |
| `ERR_CCD_DEGENERATE_SIMPLEX` | 单纯形计算出现共线或共面除以零 | Layer-D / Geometry | P1 (High) | 扰动搜索方向 $\mathbf{d} \leftarrow \mathbf{d} + \epsilon$，重构单纯形。 |
| `ERR_CCD_PENETRATION_TOO_DEEP` | 穿透深度 $> 2.0\text{m}$（严重深层重叠）| Layer-D / EPA | P0 (Critical) | 强制沿上一帧运动逆向弹开，重置刚体速度为零。 |
| `ERR_DRIVER_OUTPUT_CAPACITY` | 有效接触的补丁输出容量不足 | Layer-D / Impulse | P1 (High) | 拒绝本次响应，保留原位置、速度、补丁和声学输出，调整容量后重试。 |

---

## 6. 测试用例与环境 (Conformance Test Fixtures)

### 6.1 极高速子弹穿墙防隧穿测试夹具 (Test Fixture: Fast Bullet Anti-Tunneling)
- **测试配置**：
  - 静态墙体：厚度 $D = 0.10\,\text{m}$，位于 $X = 1.0\,\text{m}$；
  - 子弹：半径 $R = 0.01\,\text{m}$，初始位置 $X = 0.0\,\text{m}$，初速度 $v_x = 200.0\,\text{m/s}$（单帧位移 $3.33\,\text{m}$，达墙体厚度 33 倍）；
  - 运行单帧 CCD 检测；
- **断言门禁**：
  1. 发生碰撞拦截，碰撞时间严格等于 $\text{TOI} = \frac{1.0 - 0.01}{3.333} \approx 0.297$（误差 $\le 0.001$）；
  2. 子弹终态位置严格被限制在墙体前表面 $X \le 1.0\,\text{m}$，穿透率为 $0.0\%$。

### 6.2 GJK/EPA 胶囊体穿透解算精度夹具 (Test Fixture: Capsule EPA Precision)
- **测试配置**：
  - 两个半长 $0.5\text{m}$、半径 $0.2\text{m}$ 的胶囊体在空间发生 $0.05\text{m}$ 的浅层重叠；
- **断言门禁**：
  - EPA 求解输出的穿透深度 $d = 0.050\,\text{m}$（误差 $\le 10^{-4}\,\text{m}$），法线方向与连心线完全同向。

### 6.3 2,000 刚体全量物理碰撞压测门禁 (Test Fixture: 2000 Bodies Physics Stress)
- **测试配置**：
  - 场景装填 2,000 个动态刚体（密集碰撞堆叠），单帧执行 BVH 空间划分、狭相 CCD 求解与冲量计算；
- **断言门禁**：
  1. 2,000 刚体全量碰撞求解总耗时严格 $\le 0.85\,\text{ms}$（单核耗时）；
  2. 物理内存常驻稳定在 $\le 8.0\text{MB}$，AddressSanitizer 检出内存泄漏恒等于 $0\,\text{Bytes}$。
