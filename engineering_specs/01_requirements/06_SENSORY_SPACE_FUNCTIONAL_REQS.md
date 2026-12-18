# [WorldLoom-SPEC-REQ-006] 感知层空间视听与多模态刺激流水线功能需求规格说明书 (Sensory Layer Spatial Audio-Visual & Multisensory Pipeline - Functional Requirements)

> **文档唯一编号**：`WorldLoom-SPEC-REQ-006`  
> **文档修订**：`v1.0.0`  
> **WorldLoom 设计依据**：`docs/design/10-sensory-layer.md`, `docs/design/02-five-layer-architecture.md`, `docs/design/26-protocol-normative-specification.md`  
> **工程依赖**：`[Ref: WorldLoom-SPEC-REQ-001 §2 AXIOM-005, AXIOM-007]`, `[Ref: WorldLoom-SPEC-REQ-001 §3 FR-S01~S04]`, `[Ref: WorldLoom-SPEC-REQ-002 §3.3]`  

---

## 1. 视锥多边形空间几何裁剪模型 (Vision Frustum Spatial Geometry & Culling Model)

### 1.1 极坐标视锥几何定义与包络推导 (Polar Vision Frustum Geometry)
在 WorldLoom 引擎中，每个具备感知能力的观察者实体（Observer）拥有独立的空间视锥参数，定义为四元组：

$$\mathcal{V}_{\text{frustum}} = \langle \vec{P}_{\text{obs}}, \vec{f}_{\text{forward}}, \theta_{\text{fov}}, R_{\text{vision}} \rangle$$

其中：
- $\vec{P}_{\text{obs}} \in \mathbb{R}^2$：观察者二维物理世界坐标；
- $\vec{f}_{\text{forward}} = (\cos\phi, \sin\phi)$：观察者当前朝向单位向量（$\|\vec{f}\| = 1.0$）；
- $\theta_{\text{fov}} \in (0, 2\pi]$：视场角（Field of View, 如人类视场角默认 $120^\circ \approx 2.0944\text{rad}$）；
- $R_{\text{vision}} \in \mathbb{R}^+$：最大可视极限距离（默认 $50.0\text{m}$）。

```cpp
struct alignas(32) VisionFrustumDef {
    float origin[2];        // 观察者物理坐标 (8B)
    float forward[2];       // 朝向单位向量 (8B)
    float fov_radians;      // 视场角弧度 (4B)
    float max_range_meters; // 最大视距 (4B)
    float cos_half_fov;     // cos(fov / 2) 预计算缓存值 (4B)
    float ambient_vis_mod;  // 天气/光照能见度修正系数 ∈ [0.0, 1.0] (4B)

    [[nodiscard]] constexpr bool FastRangeCheck(float target_x, float target_y) const noexcept {
        float dx = target_x - origin[0];
        float dy = target_y - origin[1];
        float effective_range = max_range_meters * ambient_vis_mod;
        return (dx * dx + dy * dy) <= (effective_range * effective_range);
    }
};
static_assert(sizeof(VisionFrustumDef) == 32, "VisionFrustumDef must be 32 bytes");
```

### 1.2 几何内外判定方程与能见度调制 (Frustum Inclusion & Visibility Modulation)
对于空间目标实体 $e$（坐标 $\vec{P}_e$），判定其是否落在未受遮挡的视锥几何范围内：

1. **欧氏距离与视距门限**：
   $$d = \|\vec{P}_e - \vec{P}_{\text{obs}}\|, \quad d \le R_{\text{effective}} = R_{\text{vision}} \cdot V_{\text{weather}} \cdot V_{\text{lighting}}$$
2. **夹角余弦判定**：
   $$\cos\theta = \frac{(\vec{P}_e - \vec{P}_{\text{obs}}) \cdot \vec{f}_{\text{forward}}}{d}$$
   $$\text{InFrustum}(e) \iff d \le R_{\text{effective}} \quad \land \quad \cos\theta \ge \cos\left(\frac{\theta_{\text{fov}}}{2}\right)$$
3. **基础视觉置信度计算**：
   $$c_{\text{vision, base}}(e) = \left(1.0 - \frac{d}{R_{\text{effective}}}\right) \cdot \left(\frac{\cos\theta - \cos(\theta_{\text{fov}}/2)}{1.0 - \cos(\theta_{\text{fov}}/2)}\right)^{0.5}$$

---

## 2. 空间线段 BVH 树加速视线遮挡 (LOS Occlusion) 求交算法

### 2.1 层次包围盒 (BVH) 树拓扑与内存排布 (BVH Tree Memory Layout)
为了在 $O(\log N)$ 时间内完成上千次视线阻挡（Line-of-Sight, LOS）求交，场景静态障碍物（墙体、建筑）与大型实体维护平铺连续数组的 BVH 树：

```cpp
struct alignas(32) BVHLinearNode {
    float aabb_min[2];       // 包围盒最小点 (8B)
    float aabb_max[2];       // 包围盒最大点 (8B)
    uint32_t primitives_offset; // 叶子节点线段起始偏移 (4B)
    uint16_t primitives_count;  // 叶子节点线段数量 (0 表示中间节点) (2B)
    uint16_t second_child_offset;// 右子节点在平铺数组中的索引 (2B)
    uint8_t  split_axis;        // 分割轴 (0: X轴, 1: Y轴) (1B)
    uint8_t  reserved[7];       // 对齐填充 (7B)
};
static_assert(sizeof(BVHLinearNode) == 32, "BVHLinearNode must be 32 bytes");

struct alignas(16) ObstacleSegment {
    float start[2]; // 线段起点 (8B)
    float end[2];   // 线段终点 (8B)
};
static_assert(sizeof(ObstacleSegment) == 16, "ObstacleSegment must be 16 bytes");
```

### 2.2 射线-线段精确求交微积分几何推导 (Ray-Segment Exact Intersection)
设视线段为 $\vec{P}(t) = \vec{P}_{\text{obs}} + t (\vec{P}_e - \vec{P}_{\text{obs}}), \quad t \in [0.0, 1.0]$。  
障碍物线段为 $\vec{S}(u) = \vec{A} + u (\vec{B} - \vec{A}), \quad u \in [0.0, 1.0]$。

令 $\vec{D} = \vec{P}_e - \vec{P}_{\text{obs}}$，$\vec{E} = \vec{B} - \vec{A}$，$\vec{K} = \vec{A} - \vec{P}_{\text{obs}}$。  
联立二维向量方程 $\vec{P}_{\text{obs}} + t \vec{D} = \vec{A} + u \vec{E}$，通过二维叉积（外积）求解参数 $t, u$：

$$t = \frac{\vec{K} \times \vec{E}}{\vec{D} \times \vec{E}} = \frac{K_x E_y - K_y E_x}{D_x E_y - D_y E_x}, \quad u = \frac{\vec{K} \times \vec{D}}{\vec{D} \times \vec{E}} = \frac{K_x D_y - K_y D_x}{D_x E_y - D_y E_x}$$

- **有效遮挡判据**：
  $$\text{IsOccluded} \iff (\vec{D} \times \vec{E} \neq 0) \quad \land \quad (0.001 < t < 0.999) \quad \land \quad (0.0 \le u \le 1.0)$$
- **最终视觉置信度修正**：
  若发生不透明遮挡，则 $c_{\text{vis}}(e) = 0.0$；若穿过半透明介质（烟雾、树丛），置信度按介质透光率连续乘法衰减：
  $$c_{\text{vis, final}}(e) = c_{\text{vis, base}}(e) \cdot \prod_{k \in \text{Translucent}} (1.0 - \text{Opacity}_k)$$

---

## 3. 声学距离对数衰减与介质吸收物理模型 (Acoustic Logarithmic Decay & Absorption)

### 3.1 声学距离平方反比与分贝对数衰减方程 (Inverse-Square Law & Decibel Decay)
世界中发生的物理事件（如爆炸、交火、脚步、脚步声、呼喊）在原点激发声级 $L_0$（单位: $\text{dB SPL}$）。声波在二维/三维介质中传播时遵循几何扩散对数衰减：

$$L(d) = L_0 - 20\log_{10}(\max(1.0, d)) - \sum_{k \in \text{WallObstacles}} \Delta L_{\text{wall}, k} - \alpha_{\text{air}} \cdot d$$

其中：
- $d = \|\vec{P}_{\text{sound}} - \vec{P}_{\text{obs}}\|$：物理传播欧氏距离；
- $\Delta L_{\text{wall}, k}$：穿透第 $k$ 道墙体的固定隔声量（如木门: $10.0\text{dB}$，混凝土墙: $25.0\text{dB}$）；
- $\alpha_{\text{air}}$：空气吸收系数（标准工况下取 $0.005\text{dB/m}$）。

### 3.2 听觉感知门限与方位角误差模型 (Acoustic Threshold & Angular Jitter)
- **有效可听判据**：
  $$L(d) \ge L_{\text{threshold}} = 20.0\,\text{dB SPL}$$
  凡低于 $20.0\text{dB}$ 的声学刺激在 Layer-S 管道前置剔除，不予生成感知事件。
- **听觉置信度与方位角弥散推导**：
  声音到达观察者时，其感知置信度 $c_{\text{audio}}$ 与方位角感知不确定度 $\sigma_\theta$ 满足：
  $$c_{\text{audio}} = \text{clamp}\left(\frac{L(d) - 20.0}{L_{\text{nominal}} - 20.0}, 0.0, 1.0\right), \quad \sigma_\theta = \sigma_{\max} \cdot \left(1.0 - c_{\text{audio}}\right)$$
  观察者据此生成带有空间误差椭圆的推断声源坐标，注入 Layer-N 认知图谱。

---

## 4. 多模态感知刺激聚合流水线与 Observation PDU 生成 (Multisensory Pipeline & PDU)

### 4.1 视听多模态刺激聚合融合算子 (Multisensory Fusion Operator)
当同一个实体在同一 Tick 内同时激发视觉与声学信号时，Layer-S 执行独立证据 Noisy-OR 融合：

$$c_{\text{fused}} = 1.0 - (1.0 - c_{\text{vis, final}}) \cdot (1.0 - c_{\text{audio}})$$

### 4.2 观察包二进制数据结构 (Observation Event Struct)

```cpp
// 严格符合 64 字节 Cache-Line 对齐的感知观测包
struct alignas(64) ObservationEventPDU {
    uint32_t observer_handle_idx;    // 观察者实体索引 (4B)
    uint32_t observer_handle_gen;    // 观察者实体代际 (4B)
    uint32_t target_entity_idx;      // 被观测实体索引 (4B)
    uint32_t target_entity_gen;      // 被观测实体代际 (4B)
    float    estimated_position[2];  // 观测估计坐标 (8B)
    float    confidence;             // 融合综合置信度 c ∈ [0.0, 1.0] (4B)
    float    perceived_decibels;     // 感知声级 (dB) (4B)
    uint16_t sensory_modality_flags; // 模态位图 (0x01: VISUAL, 0x02: AUDIO, 0x04: DIRECT) (2B)
    uint16_t stimulus_type_id;       // 刺激类别 (2B)
    uint64_t observation_tick;       // 观测发生的全局 Tick (8B)
    uint8_t  has_direct_los;         // 是否具备无遮挡直视视线 (1B)
    uint8_t  reserved[23];           // 填充补齐至 64 字节 (23B)
};
static_assert(sizeof(ObservationEventPDU) == 64, "ObservationEventPDU must be 64 bytes");
```

---

## 5. 前置/后置条件、错误矩阵与自愈策略 (Pre/Post Conditions & Error Matrix)

| 错误代码 (Spec 28) | 触发前置判定条件 | 发生子系统/算子 | 严重级别 | 系统降级与自愈策略 |
|---|---|---|---|---|
| `ERR_SENSORY_BVH_DEGENERATED` | BVH 树节点深度 $> 32$ 或退化为链表 | Layer-S / BVH Builder | P1 (High) | 标记脏位，触发后台异步 Worker 在 200ms 内完成 SAH 全量重构。 |
| `ERR_SENSORY_RAY_PARALLEL` | 视线射线与线段外积分母 $\vec{D} \times \vec{E} == 0.0$ | Layer-S / LOS Raycast | P3 (Low) | 判定为平行共线退化状态，执行共线重叠区间投影求交。 |
| `ERR_SENSORY_AUDIO_OVERLOAD` | 单帧瞬时声学事件 $> 1024$ 条 | Layer-S / AudioPipeline| P1 (High) | 仅保留分贝最高的 Top-256 条声学刺激，丢弃远端微弱声响。 |
| `ERR_SENSORY_BUFFER_OVERFLOW` | 输出 Observation PDU 队列满 | Layer-S / OutputRingBuffer | P0 (Critical) | 强制丢弃低置信度（$c < 0.2$）观测包，优先保障近距视口核心事件下发。 |

---

## 6. 测试用例与环境 (Conformance Test Fixtures)

### 6.1 真实视线遮挡 (LOS) 穿透阻断测试夹具 (Test Fixture: LOS Occlusion Barrier)
- **测试配置**：
  - 观察者放置于 $(0.0, 0.0)$，朝向 $(1.0, 0.0)$，视场角 $120^\circ$；
  - 目标实体放置于 $(10.0, 0.0)$；
  - 在 $(5.0, -2.0)$ 至 $(5.0, 2.0)$ 插入一道完全不透明混凝土墙体线段；
- **断言门禁**：
  1. `CheckLOS(obs, target)` 严格返回 `IsOccluded == true`，视觉置信度恒为 $0.0$；
  2. 将墙体线段移除后重新求交，`IsOccluded == false`，视觉置信度瞬时跃升至 $c_{\text{vis}} \ge 0.80$。

### 6.2 真实声学对数衰减与穿墙隔声测试夹具 (Test Fixture: Acoustic Barrier Decay)
- **测试配置**：
  - 在 $(0.0, 0.0)$ 激发声级 $L_0 = 100.0\text{dB}$ 的枪声；
  - 在无障碍下测量 $d_1 = 10.0\text{m}$ 与 $d_2 = 20.0\text{m}$ 处的感知声级；
  - 在 $d_1 = 10.0\text{m}$ 处插入一堵隔声量 $\Delta L = 20.0\text{dB}$ 的墙体；
- **断言门禁**：
  1. 无障碍下 $L(10\text{m}) = 100 - 20\log_{10}(10) = 80.0\text{dB}$；$L(20\text{m}) = 100 - 20\log_{10}(20) \approx 73.98\text{dB}$（满足距离加倍衰减 $6.02\text{dB}$ 定律）；
  2. 插入墙体后，$10\text{m}$ 处声级严格测量为 $80.0 - 20.0 = 60.0\text{dB}$（误差 $\le 0.01\text{dB}$）。

### 6.3 真实 2,000 观察者并发空间视听感知压测夹具 (Test Fixture: 2000 Observer Sensory Stress)
- **测试配置**：
  - 实例化 2,000 个带视锥的活跃 NPC 观察者；
  - 场景中布置 5,000 条障碍物线段（BVH 树加速）与 1,000 个动态目标；
  - 触发全量观察者执行 60Hz 视锥裁剪、BVH LOS 射线求交与多模态 PDU 封包；
- **断言门禁**：
  1. 2,000 观察者单帧总耗时严格 $\le 3.0\text{ms}$（单核耗时）；
  2. 内存常驻占用严格 $\le 36.0\text{MB}$，零动态堆分配，AddressSanitizer 检出内存泄漏 0 字节。
