# [WorldLoom-SPEC-LLD-D03] Layer-D 1024×1024 双缓冲元胞野火与微气候偏微分方程求解器详细设计说明书 (Cellular Microclimate & Wildfire PDE Solver - Low-Level Design)

> **文档唯一编号**：`WorldLoom-SPEC-LLD-D03`  
> **文档修订**：`v1.0.0`  
> **WorldLoom 设计依据**：`docs/design/07-driver-algorithm-framework.md`, `docs/design/05-world-materialization.md`, `docs/design/02-five-layer-architecture.md`, `docs/design/03-kernel-world-algebra.md`  
> **工程依赖**：`[Ref: WorldLoom-SPEC-REQ-001 §3 FR-D03]`, `[Ref: WorldLoom-SPEC-REQ-005 §2]`, `[Ref: WorldLoom-SPEC-REQ-008 §1.1, §2.1]`, `[Ref: WorldLoom-SPEC-ARCH-001 §1, §5]`, `[Ref: WorldLoom-SPEC-ICD-003 §1~§4]`, `[Ref: WorldLoom-SPEC-LLD-D01 §1~§3]`  

---

## 1. 1024×1024 元胞连续场与热量反应-扩散偏微分方程 (Reaction-Diffusion PDE Model)

### 1.1 物理网格与偏微分方程组形式化 (PDE Mathematical Formalism)
在 WorldLoom 引擎驱动层，空间 $1024\text{m} \times 1024\text{m}$ 权威区域被离散化为 $1024 \times 1024$ 个 $1.0\text{m} \times 1.0\text{m}$ 的元胞网格。每个元胞连续演化温度场 $T(x,y,t)$、燃料生物量 $F(x,y,t)$ 与湿度 $M(x,y,t)$：

$$\frac{\partial T}{\partial t} = \alpha \nabla^2 T - \mathbf{v}_{\text{wind}} \cdot \nabla T + \dot{Q}_{\text{combustion}}(F, T, M) - \beta (T - T_{\text{ambient}}) - \gamma_{\text{rad}} (T^4 - T_{\text{ambient}}^4)$$

$$\frac{\partial F}{\partial t} = -k_{\text{burn}}(T) \cdot F \cdot \mathbb{I}(T \ge T_{\text{ignition}})$$

$$\frac{\partial M}{\partial t} = -k_{\text{evap}}(T) \cdot M$$

- **物理参数与常量定义**：
  - $\alpha = 0.15\,\text{m}^2/\text{s}$：热传导扩散系数；
  - $\mathbf{v}_{\text{wind}} = \langle v_x, v_y \rangle$：全局/局部风速矢量（$\text{m/s}$）；
  - $T_{\text{ignition}} = 300.0\,{}^\circ\text{C}$：植被着火点阈值；
  - $\dot{Q}_{\text{combustion}} = q_{\text{fuel}} \cdot k_{\text{burn}} \cdot F \cdot (1.0 - 0.8 \cdot M)$：燃烧放热源项；
  - $\beta = 0.05\,\text{s}^{-1}$：空气对流散热系数；
  - $T_{\text{ambient}} = 20.0\,{}^\circ\text{C}$：环境基准温度。

---

## 2. 紧凑元胞数据结构与双缓冲连续内存布局 (Cellular Grid Memory Layout)

### 2.1 紧凑元胞状态结构体 (CellularStatePOD: 8 Bytes)

```cpp
#pragma pack(push, 1)
struct CellularStatePOD {
    uint16_t temperature_packed; // 温度量化值: T = val * 0.05 - 50.0 (范围 -50°C ~ 1500°C) (2B)
    uint8_t  fuel_biomass;       // 燃料生物量: 0~255 对应 0.0 ~ 25.5 kg/m² (1B)
    uint8_t  moisture;           // 湿度百分比: 0~100% (1B)
    int8_t   wind_u;             // 局部风向 X 分量 (-128 ~ 127, 量化步长 0.1 m/s) (1B)
    int8_t   wind_v;             // 局部风向 Y 分量 (-128 ~ 127, 量化步长 0.1 m/s) (1B)
    uint8_t  burn_flags;         // 状态位 (0: UNBURNED, 1: IGNITED, 2: BURNING, 3: ASH) (1B)
    uint8_t  elevation;          // 地形高度坡度 (影响上坡燃烧加剧) (1B)
};
#pragma pack(pop)
static_assert(sizeof(CellularStatePOD) == 8, "CellularStatePOD must be exactly 8 bytes");
```

### 2.2 16.0MB 双缓冲连续物理内存拓扑 (Double-Buffering Topology)

```
[ 双缓冲元胞野火网格: 1024 x 1024 x 8B = 8.0MB per buffer, Total = 16.0MB ]
+---------------------------------------------------------------------------------------------------+
| Read Buffer (当前 Tick 物理只读输入)  : Grid_A [1024][1024] (8.0MB, 64B Cache对齐连续物理内存)       |
+---------------------------------------------------------------------------------------------------+
| Write Buffer (计算新状态输出)          : Grid_B [1024][1024] (8.0MB, 64B Cache对齐连续物理内存)       |
+---------------------------------------------------------------------------------------------------+
  (单步演化完成后原子交换指针: std::swap(read_grid_, write_grid_))
```

---

## 3. 五点差分离散化与 SIMD 向量化求解算子 (Finite-Difference SIMD Solver)

### 3.1 空间五点差分与逆风对流格式 (Numerical Discretization)

```cpp
// 单元胞 PDE 单步时间积分算子 (Δt = 0.016666s, Δx = 1.0m)
[[nodiscard]] inline CellularStatePOD StepCellPDE(
    const CellularStatePOD* grid_read,
    int32_t x,
    int32_t y,
    float dt
) noexcept {
    constexpr int32_t W = 1024;
    const auto& curr = grid_read[y * W + x];

    float T_c = static_cast<float>(curr.temperature_packed) * 0.05f - 50.0f;
    float F_c = static_cast<float>(curr.fuel_biomass) * 0.1f;
    float M_c = static_cast<float>(curr.moisture) / 100.0f;

    // 1. 边界拉普拉斯热传导: ∇²T ≈ T_left + T_right + T_up + T_down - 4*T_c
    float T_l = (x > 0) ? (static_cast<float>(grid_read[y * W + (x - 1)].temperature_packed) * 0.05f - 50.0f) : T_c;
    float T_r = (x < W - 1) ? (static_cast<float>(grid_read[y * W + (x + 1)].temperature_packed) * 0.05f - 50.0f) : T_c;
    float T_u = (y > 0) ? (static_cast<float>(grid_read[(y - 1) * W + x].temperature_packed) * 0.05f - 50.0f) : T_c;
    float T_d = (y < W - 1) ? (static_cast<float>(grid_read[(y + 1) * W + x].temperature_packed) * 0.05f - 50.0f) : T_c;
    float laplacian_T = (T_l + T_r + T_u + T_d - 4.0f * T_c);

    // 2. 逆风对流 (Upwind Advection)
    float vx = static_cast<float>(curr.wind_u) * 0.1f;
    float vy = static_cast<float>(curr.wind_v) * 0.1f;
    float adv_x = (vx >= 0.0f) ? (vx * (T_c - T_l)) : (vx * (T_r - T_c));
    float adv_y = (vy >= 0.0f) ? (vy * (T_c - T_u)) : (vy * (T_d - T_c));

    // 3. 燃烧反应源项
    float Q_comb = 0.0f;
    uint8_t next_burn_flags = curr.burn_flags;
    if (T_c >= 300.0f && F_c > 0.1f && M_c < 0.8f) {
        next_burn_flags = 2; // BURNING
        float burn_rate = 0.2f * (T_c / 300.0f);
        float dF = burn_rate * dt;
        F_c = std::max(0.0f, F_c - dF);
        Q_comb = 1500.0f * dF * (1.0f - M_c);
    } else if (F_c <= 0.1f && curr.burn_flags == 2) {
        next_burn_flags = 3; // ASH
    }

    // 4. 显式欧拉积分推进温度
    float dT_dt = (0.15f * laplacian_T) - (adv_x + adv_y) + Q_comb - (0.05f * (T_c - 20.0f));
    float T_next = std::clamp(T_c + dT_dt * dt, -50.0f, 1500.0f);

    // 打包输出新状态
    CellularStatePOD out{};
    out.temperature_packed = static_cast<uint16_t>((T_next + 50.0f) * 20.0f);
    out.fuel_biomass = static_cast<uint8_t>(std::clamp(F_c * 10.0f, 0.0f, 255.0f));
    out.moisture = curr.moisture;
    out.wind_u = curr.wind_u;
    out.wind_v = curr.wind_v;
    out.burn_flags = next_burn_flags;
    out.elevation = curr.elevation;
    return out;
}
```

---

## 4. 实体热耦合与燃烧伤害原子补丁输出 (Entity Thermal Coupling & Patch Generation)

- **空间采样映射**：
  物理主循环中遍历空间稠密实体切片，将实体坐标 $(P_x, P_y)$ 映射至元胞坐标 $(c_x = \lfloor P_x \rfloor, c_y = \lfloor P_y \rfloor)$；
- **伤害补丁生成**：
  若元胞 `burn_flags == 2`（处于剧烈燃烧状态，温度 $T \ge 300\,{}^\circ\text{C}$）：
  向 `BufferedPatchSet` 输出原子补丁：
  1. `ADD_SCALAR`: `Health.current -= 15.0f * Δt`（每秒 15 点灼烧伤害）；
  2. `BIT_OR`: `StatusFlags |= STATUS_BURNING`；
  3. `AcousticStimulus`: 向 Layer-S 发出音量为 $60\text{dB}$ 的野火噼啪声学刺激。

---

## 5. 错误矩阵、安全断言与边界守卫 (Error Matrix & Safety Bounds)

| 错误代码 (Spec 28) | 触发判定条件 | 发生子系统/算子 | 严重级别 | 系统降级与自愈策略 |
|---|---|---|---|---|
| `ERR_CELLULAR_TEMPERATURE_NAN_INF` | 浮点差分计算产生 NaN 或 Inf | Layer-D / Wildfire | P0 (Critical) | 算子级重置该元胞温度为 $20.0\,{}^\circ\text{C}$ 并记录告警。 |
| `ERR_CELLULAR_INDEX_OUT_OF_BOUNDS` | 访问坐标超出 $[0, 1023]$ 网格边界 | Layer-D / Grid | P0 (Critical) | 硬件边界截断，返回边界元胞只读副本。 |
| `ERR_CELLULAR_PDE_CFL_VIOLATION` | 扩散系数使 $\frac{\alpha \Delta t}{\Delta x^2} > 0.25$ 触发数值爆炸 | Layer-D / PDE | P1 (High) | 自动将单帧离散步长对半拆解为 2 个 Sub-steps 积分。 |

---

## 6. 测试用例与环境 (Conformance Test Fixtures)

### 6.1 真实风向驱动野火椭圆蔓延测试夹具 (Test Fixture: Wind-Driven Elliptic Wildfire)
- **测试配置**：
  - 在 $(512, 512)$ 点燃中心火源（$T = 800\,{}^\circ\text{C}$），设置东向水平风速 $v_x = 10.0\,\text{m/s}, v_y = 0.0$；
  - 连续执行 600 帧（$10.0\text{s}$）差分步进；
- **断言门禁**：
  1. 火场蔓延呈现严格椭圆形态，东向（顺风）蔓延距离严格为西向（逆风）的 $4.0 \pm 0.2$ 倍；
  2. 燃烧区与未燃烧区边界过渡光滑无棋盘格数值震荡。

### 6.2 高湿度阻燃物理拦截测试夹具 (Test Fixture: Moisture Firebreak Invariant)
- **测试配置**：
  - 在火势前行路径上布置一排湿度 $M = 100\%$（河流/湿地）的元胞屏障；
- **断言门禁**：
  - 火势在遭遇高湿度元胞后温度强制受阻于 $T_{\text{ignition}}$ 之下，野火无法穿透屏障蔓延。

### 6.3 1024×1024 全量元胞 60Hz 步进性能压测门禁 (Test Fixture: 1M Cells PDE Stress)
- **测试配置**：
  - 全量 $1,048,576$ 元胞全网格进行单步差分积分与双缓冲 Ping-Pong 指针切换；
- **断言门禁**：
  1. 全量 100 万元胞单步求解总耗时严格 $\le 0.90\,\text{ms}$（单核耗时）；
  2. 物理内存常驻稳定在 $\le 16.5\text{MB}$，AddressSanitizer 检出内存泄漏恒等于 $0\,\text{Bytes}$。
