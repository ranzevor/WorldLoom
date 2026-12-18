# [WorldLoom-SPEC-LLD-D04] Layer-D 二维浅水方程（SWE）水文流动与重力侵蚀求解器详细设计说明书 (Hydrology Shallow Water Equations & Erosion Solver - Low-Level Design)

> **文档唯一编号**：`WorldLoom-SPEC-LLD-D04`  
> **文档修订**：`v1.0.0`  
> **WorldLoom 设计依据**：`docs/design/07-driver-algorithm-framework.md`, `docs/design/05-world-materialization.md`, `docs/design/02-five-layer-architecture.md`, `docs/design/03-kernel-world-algebra.md`  
> **工程依赖**：`[Ref: WorldLoom-SPEC-REQ-005 §2]`, `[Ref: WorldLoom-SPEC-REQ-008 §1.1, §2.1]`, `[Ref: WorldLoom-SPEC-ARCH-001 §1, §5]`, `[Ref: WorldLoom-SPEC-ICD-003 §1~§4]`, `[Ref: WorldLoom-SPEC-LLD-D01 §1~§3]`, `[Ref: WorldLoom-SPEC-LLD-D03 §1~§3]`  

---

## 1. 二维浅水方程组 (Saint-Venant SWE) 与重力侵蚀物理模型 (Hydrology Mathematical Formalism)

### 1.1 二维浅水方程守恒律形式 (2D Saint-Venant Equations)
在 WorldLoom 引擎驱动层，地表水文流动采用双曲型守恒偏微分方程组（2D Shallow Water Equations）进行连续仿真：

$$\frac{\partial h}{\partial t} + \frac{\partial (hu)}{\partial x} + \frac{\partial (hv)}{\partial y} = S_{\text{rain}} - S_{\text{infil}}$$

$$\frac{\partial (hu)}{\partial t} + \frac{\partial}{\partial x}\left(hu^2 + \frac{1}{2}gh^2\right) + \frac{\partial (huv)}{\partial y} = -gh \frac{\partial z_{\text{bed}}}{\partial x} - C_f u \sqrt{u^2 + v^2}$$

$$\frac{\partial (hv)}{\partial t} + \frac{\partial (huv)}{\partial x} + \frac{\partial}{\partial y}\left(hv^2 + \frac{1}{2}gh^2\right) = -gh \frac{\partial z_{\text{bed}}}{\partial y} - C_f v \sqrt{u^2 + v^2}$$

- **物理参数与常量定义**：
  - $h(x,y,t)$：局部水深（$\text{m}$）；
  - $u(x,y,t), v(x,y,t)$：沿 $X, Y$ 轴的水流水平速度分量（$\text{m/s}$）；
  - $z_{\text{bed}}(x,y)$：基底河床与地表地形高程（$\text{m}$）；
  - $g = 9.81\,\text{m/s}^2$：重力加速度；
  - $C_f = \frac{g n^2}{h^{1/3}}$：曼宁底摩擦阻力系数（$n = 0.035$ 为粗糙度）；
  - $h_{\text{dry}} = 10^{-4}\,\text{m}$：干湿边界截断阈值（低于此值视为干地，流速强制置零）。

### 1.2 泥沙输运与重力侵蚀沉积方程 (Sediment Transport & Soil Erosion)

$$\frac{\partial z_{\text{bed}}}{\partial t} = D_{\text{deposition}} - E_{\text{erosion}} = k_{\text{dep}} S_{\text{sed}} - k_{\text{ero}} \|\mathbf{u}\| \cdot \max(0, -\nabla z_{\text{bed}} \cdot \frac{\mathbf{u}}{\|\mathbf{u}\|})$$

---

## 2. 紧凑水文元胞数据结构与内存排布 (Hydrology Grid Memory Layout)

### 2.1 紧凑元胞结构体定义 (HydrologyCellPOD: 8 Bytes)

```cpp
#pragma pack(push, 1)
struct HydrologyCellPOD {
    uint16_t water_height_packed; // 水深: h = val * 0.001f (范围 0.0m ~ 65.535m, 精度 1mm) (2B)
    int16_t  velocity_u_packed;   // X 水流速度: u = val * 0.001f (范围 -32.7m/s ~ +32.7m/s) (2B)
    int16_t  velocity_v_packed;   // Y 水流速度: v = val * 0.001f (范围 -32.7m/s ~ +32.7m/s) (2B)
    uint8_t  sediment_density;    // 悬浮泥沙密度: 0~255 对应 0.0 ~ 25.5 kg/m³ (1B)
    int8_t   bed_delta_mm;        // 单帧河床侵蚀/淤积增量: -128mm ~ +127mm (1B)
};
#pragma pack(pop)
static_assert(sizeof(HydrologyCellPOD) == 8, "HydrologyCellPOD must be exactly 8 bytes");
```

### 2.2 16.0MB 双缓冲连续物理内存拓扑 (Double-Buffering Topology)

```
[ 1024 x 1024 水文网格双缓冲物理内存: 1024 x 1024 x 8B = 8.0MB per buffer, Total = 16.0MB ]
+---------------------------------------------------------------------------------------------------+
| Read Buffer (当前 Tick 物理输入)  : HydroGrid_A [1024][1024] (8.0MB, 64B Cache对齐连续物理内存)     |
+---------------------------------------------------------------------------------------------------+
| Write Buffer (计算新状态输出)     : HydroGrid_B [1024][1024] (8.0MB, 64B Cache对齐连续物理内存)     |
+---------------------------------------------------------------------------------------------------+
  (单步求解完成后原子交换指针: std::swap(read_hydro_grid_, write_hydro_grid_))
```

---

## 3. 有限体积法与通量限制器求解算子 (Finite-Volume SWE Solver)

### 3.1 显式有限体积法离散步进算子 (SWE Discretization Algorithm)

```cpp
[[nodiscard]] inline HydrologyCellPOD StepHydroCell(
    const HydrologyCellPOD* grid_read,
    const float* terrain_heightmap,
    int32_t x,
    int32_t y,
    float dt
) noexcept {
    constexpr int32_t W = 1024;
    constexpr float g = 9.81f;
    constexpr float h_dry = 0.0001f; // 0.1mm 干湿截断

    int32_t idx = y * W + x;
    const auto& curr = grid_read[idx];
    float h_c = static_cast<float>(curr.water_height_packed) * 0.001f;
    float u_c = static_cast<float>(curr.velocity_u_packed) * 0.001f;
    float v_c = static_cast<float>(curr.velocity_v_packed) * 0.001f;
    float z_c = terrain_heightmap[idx];

    if (h_c <= h_dry) {
        // 干地网格快速跳过
        HydrologyCellPOD out = curr;
        out.velocity_u_packed = 0;
        out.velocity_v_packed = 0;
        return out;
    }

    // 1. 计算四周水面高程 η = z_bed + h
    float eta_c = z_c + h_c;
    float eta_l = (x > 0) ? (terrain_heightmap[idx - 1] + static_cast<float>(grid_read[idx - 1].water_height_packed) * 0.001f) : eta_c;
    float eta_r = (x < W - 1) ? (terrain_heightmap[idx + 1] + static_cast<float>(grid_read[idx + 1].water_height_packed) * 0.001f) : eta_c;
    float eta_u = (y > 0) ? (terrain_heightmap[idx - W] + static_cast<float>(grid_read[idx - W].water_height_packed) * 0.001f) : eta_c;
    float eta_d = (y < W - 1) ? (terrain_heightmap[idx + W] + static_cast<float>(grid_read[idx + W].water_height_packed) * 0.001f) : eta_c;

    // 2. 静水压力梯度加速度与重力驱动项
    float du_dt = -g * (eta_r - eta_l) * 0.5f;
    float dv_dt = -g * (eta_d - eta_u) * 0.5f;

    // 3. 曼宁底摩擦阻力衰减 (隐式格式保障数值稳定)
    float speed = std::sqrt(u_c * u_c + v_c * v_c);
    float friction = (g * 0.035f * 0.035f) / std::pow(std::max(0.01f, h_c), 0.333f);
    float drag_factor = 1.0f / (1.0f + friction * speed * dt);

    float u_next = (u_c + du_dt * dt) * drag_factor;
    float v_next = (v_c + dv_dt * dt) * drag_factor;

    // 4. 连续性方程更新水深: ∂h/∂t = -∇·(h u)
    float flux_x_in  = (x > 0) ? (static_cast<float>(grid_read[idx - 1].water_height_packed) * 0.001f * std::max(0.0f, static_cast<float>(grid_read[idx - 1].velocity_u_packed) * 0.001f)) : 0.0f;
    float flux_x_out = (x < W - 1) ? (h_c * std::max(0.0f, u_next)) : 0.0f;
    float flux_y_in  = (y > 0) ? (static_cast<float>(grid_read[idx - W].water_height_packed) * 0.001f * std::max(0.0f, static_cast<float>(grid_read[idx - W].velocity_v_packed) * 0.001f)) : 0.0f;
    float flux_y_out = (y < W - 1) ? (h_c * std::max(0.0f, v_next)) : 0.0f;

    float dh_dt = (flux_x_in - flux_x_out) + (flux_y_in - flux_y_out);
    float h_next = std::max(0.0f, h_c + dh_dt * dt);

    // 5. 泥沙侵蚀与沉积计算
    float slope = std::sqrt((eta_r - eta_l) * (eta_r - eta_l) + (eta_d - eta_u) * (eta_d - eta_u)) * 0.5f;
    float erosion_capacity = 0.05f * speed * slope;
    float curr_sediment = static_cast<float>(curr.sediment_density) * 0.1f;
    float d_sediment = (erosion_capacity - curr_sediment) * 0.1f * dt;

    HydrologyCellPOD out{};
    out.water_height_packed = static_cast<uint16_t>(std::clamp(h_next * 1000.0f, 0.0f, 65535.0f));
    out.velocity_u_packed = static_cast<int16_t>(std::clamp(u_next * 1000.0f, -32768.0f, 32767.0f));
    out.velocity_v_packed = static_cast<int16_t>(std::clamp(v_next * 1000.0f, -32768.0f, 32767.0f));
    out.sediment_density = static_cast<uint8_t>(std::clamp((curr_sediment + d_sediment) * 10.0f, 0.0f, 255.0f));
    out.bed_delta_mm = static_cast<int8_t>(std::clamp(-d_sediment * 1000.0f, -128.0f, 127.0f));
    return out;
}
```

---

## 4. 实体浮力、流体拖拽与地貌形变 PatchSet 输出 (Hydrodynamic Coupling)

- **实体受力采样与补丁生成**：
  物理循环中获取实体物理坐标 $(P_x, P_y)$ 对应的水深 $h$ 与流速 $\mathbf{u} = \langle u, v \rangle$；
  1. **阿基米德浮力**：若实体浸没水下，向 `BufferedPatchSet` 输出垂直升力补丁 $\mathbf{F}_{\text{buoyancy}} = \rho_{\text{water}} g V_{\text{submerged}}$；
  2. **水动力拖拽冲刷**：输出水平拖拽力 $\mathbf{F}_{\text{drag}} = 0.5 \rho C_d A \|\mathbf{u} - \mathbf{v}_{\text{ent}}\| (\mathbf{u} - \mathbf{v}_{\text{ent}})$；
  3. **淹溺窒息判定**：若 $h \ge 2.0\text{m}$ 且实体不具备水下呼吸 Trait，每秒输出 10 点溺水扣血补丁。

---

## 5. 错误矩阵、安全断言与边界守卫 (Error Matrix & Safety Bounds)

| 错误代码 (Spec 28) | 触发判定条件 | 发生子系统/算子 | 严重级别 | 系统降级与自愈策略 |
|---|---|---|---|---|
| `ERR_HYDROLOGY_WATER_NAN_INF` | 水深或流速计算产生 NaN/Inf 浮点异常 | Layer-D / SWE Solver | P0 (Critical) | 强制将该元胞水深与流速置零，阻止全图数值污染。 |
| `ERR_HYDROLOGY_CFL_STEP_OVERFLOW` | 波速 $c = \sqrt{gh}$ 过快使 CFL $> 0.5$ | Layer-D / Numerics | P1 (High) | 自动将单帧积分切分为 2 个 Sub-steps 迭代求解。 |
| `ERR_HYDROLOGY_NEGATIVE_DEPTH_DETECTED`| 质量通量流出超过网格存水量导致 $h < 0$ | Layer-D / MassFlux | P1 (High) | 算子级截断 $h \leftarrow 0$，并按比例限制流出通量。 |

---

## 6. 测试用例与环境 (Conformance Test Fixtures)

### 6.1 经典一维/二维溃坝水波传播测试夹具 (Test Fixture: Dam Break Benchmark)
- **测试配置**：
  - 初始水库水深 $h_0 = 10.0\,\text{m}$，下游干地 $h_{\text{downstream}} = 0.0\,\text{m}$；
  - 瞬时移除闸门，记录 $2.0\text{s}$ 后的波前传播速度 $v_{\text{front}}$ 与理论值 $2\sqrt{g h_0} = 19.81\,\text{m/s}$ 比对；
- **断言门禁**：
  1. 波前实际传播速度误差严格 $\le 1.5\%$；
  2. 水波后方水面保持光滑单调递减，无高频数值发散震荡。

### 6.2 坡面重力径流汇聚与河谷侵蚀下切夹具 (Test Fixture: Riverbed Erosion Formation)
- **测试配置**：
  - 设定 V 型倾斜坡度地形，在山顶连续均匀注入降雨水流 $S_{\text{rain}} = 0.1\,\text{m/s}$；
  - 连续演化 3,600 帧（模拟 $60\text{s}$ 径流）；
- **断言门禁**：
  1. 水流 100% 沿坡面重力梯度自发汇聚至中心低洼线形成稳定水流（流速 $\ge 5.0\,\text{m/s}$）；
  2. 河床中心元胞高程因冲刷侵蚀产生显著下切（$\Delta z_{\text{bed}} < -0.10\,\text{m}$）。

### 6.3 1024×1024 全网格 60Hz 步进性能压测门禁 (Test Fixture: 1M Cells SWE Stress)
- **测试配置**：
  - 全量 $1,048,576$ 元胞全网格进行单步 Saint-Venant 方程与泥沙侵蚀积分；
- **断言门禁**：
  1. 全量 100 万元胞单步求解总耗时严格 $\le 0.95\,\text{ms}$（单核耗时）；
  2. 物理内存常驻稳定在 $\le 16.5\text{MB}$，AddressSanitizer 检出内存泄漏恒等于 $0\,\text{Bytes}$。
