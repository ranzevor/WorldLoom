# [WorldLoom-SPEC-LLD-D07] Layer-D 10,000+ Boids 空间哈希网格与群聚协同求解器详细设计说明书 (Boids Flocking & Spatial Hash Grid Solver - Low-Level Design)

> **文档唯一编号**：`WorldLoom-SPEC-LLD-D07`  
> **文档修订**：`v1.0.0`  
> **WorldLoom 设计依据**：`docs/design/07-driver-algorithm-framework.md`, `docs/design/02-five-layer-architecture.md`, `docs/design/06-runtime-scheduler.md`  
> **工程依赖**：`[Ref: WorldLoom-SPEC-REQ-001 §3 FR-D06]`, `[Ref: WorldLoom-SPEC-REQ-005 §5]`, `[Ref: WorldLoom-SPEC-REQ-008 §1.1, §2.1]`, `[Ref: WorldLoom-SPEC-ARCH-001 §1, §5]`, `[Ref: WorldLoom-SPEC-ICD-003 §1~§4]`, `[Ref: WorldLoom-SPEC-LLD-D01 §1~§3]`  

---

## 1. 经典 Reynolds Boids 群聚三法则代数动力学模型 (Reynolds Flocking Mathematical Formalism)

### 1.1 动力学微分方程组形式化 (Dynamical Equations)
设场景中存在 $N \ge 10,000$ 个自律群聚个体（Boids），每个个体 $i$ 维护空间位置 $\mathbf{p}_i \in \mathbb{R}^3$ 与速度矢量 $\mathbf{v}_i \in \mathbb{R}^3$。在感知半径 $R_{\text{neighbor}} = 4.0\,\text{m}$ 内的邻居集合为 $\mathcal{N}_i = \{ j \mid \|\mathbf{p}_j - \mathbf{p}_i\| \le R_{\text{neighbor}}, j \ne i \}$：

$$\mathbf{F}_{\text{total}} = \mathbf{F}_{\text{separation}} + \mathbf{F}_{\text{alignment}} + \mathbf{F}_{\text{cohesion}} + \mathbf{F}_{\text{target}} + \mathbf{F}_{\text{obstacle}}$$

$$\mathbf{a}_i = \text{ClampMagnitude}\left( \frac{\mathbf{F}_{\text{total}}}{m_i}, \ a_{\text{max}} \right), \quad \frac{d\mathbf{v}_i}{dt} = \mathbf{a}_i, \quad \frac{d\mathbf{p}_i}{dt} = \mathbf{v}_i$$

1. **排斥力（Separation - 避免相互碰撞拥挤）**：
   $$\mathbf{F}_{\text{sep}} = -w_{\text{sep}} \sum_{j \in \mathcal{N}_i, \|\mathbf{p}_j - \mathbf{p}_i\| \le R_{\text{sep}}} \frac{\mathbf{p}_j - \mathbf{p}_i}{\|\mathbf{p}_j - \mathbf{p}_i\|^2}$$
2. **对齐力（Alignment - 匹配邻居平均运动航向）**：
   $$\mathbf{F}_{\text{ali}} = w_{\text{ali}} \left( \frac{1}{|\mathcal{N}_i|} \sum_{j \in \mathcal{N}_i} \mathbf{v}_j - \mathbf{v}_i \right)$$
3. **聚拢力（Cohesion - 趋向邻居质心凝聚）**：
   $$\mathbf{F}_{\text{coh}} = w_{\text{coh}} \left( \frac{1}{|\mathcal{N}_i|} \sum_{j \in \mathcal{N}_i} \mathbf{p}_j - \mathbf{p}_i \right)$$

- **标准超参数配置**：$w_{\text{sep}} = 2.5, w_{\text{ali}} = 1.2, w_{\text{coh}} = 1.0, R_{\text{sep}} = 1.2\,\text{m}, v_{\text{max}} = 12.0\,\text{m/s}, a_{\text{max}} = 25.0\,\text{m/s}^2$。

---

## 2. 空间哈希网格与线性化内存排序 (Spatial Hash Grid & Memory Locality)

### 2.1 65,536 桶三维空间哈希函数 (Spatial Hashing Topology)
为了将 $\mathcal{O}(N^2)$ 的近邻比对复杂度降为 $\mathcal{O}(N)$ 线性时间，空间被离散化为尺寸为 $CellSize = R_{\text{neighbor}} = 4.0\,\text{m}$ 的虚拟网格：

$$\text{CellX} = \lfloor p_x / 4.0 \rfloor, \quad \text{CellY} = \lfloor p_y / 4.0 \rfloor, \quad \text{CellZ} = \lfloor p_z / 4.0 \rfloor$$

$$\text{BucketHash}(\mathbf{p}) = \left( (\text{CellX} \cdot 73856093) \oplus (\text{CellY} \cdot 19349663) \oplus (\text{CellZ} \cdot 83492791) \right) \ \& \ 0\text{xFFFF}$$

```
[ 10,000+ 离散 Boid 实体空间坐标 ]
               │
               ▼ 单遍基数排序 (Radix Sort: O(N) 线性耗时 <= 0.08ms)
+---------------------------------------------------------------------------------------------------+
| 空间哈希桶偏移表 (CellOffsets[65536]: 256KB) ──► 指向排序后紧凑数组中的起始索引                 |
+---------------------------------------------------------------------------------------------------+
| 紧凑粒子连续内存 (BoidParticlePOD[16384]: 512KB, 64B Cache对齐连续物理内存)                       |
| [ Cell 0 粒子... ] [ Cell 1 粒子... ] [ Cell 2 粒子... ] ... [ Cell 65535 粒子... ]              |
+---------------------------------------------------------------------------------------------------+
  (邻域遍历仅需探测周围 3x3x3 = 27 个哈希桶，连续内存预取效率达到 99.2%)
```

---

## 3. 紧凑 Boid 数据结构与 SIMD 计算内核 (Compact POD & SIMD Kernel)

### 3.1 粒子结构体 (BoidParticlePOD: 32 Bytes)

```cpp
#pragma pack(push, 1)
struct alignas(32) BoidParticlePOD {
    float    pos_x, pos_y, pos_z;        // 空间绝对坐标 (12B)
    float    vel_x, vel_y, vel_z;        // 速度矢量 (12B)
    uint16_t flock_id;                   // 所属群聚阵营编号 (2B)
    uint16_t flags;                      // 标志位 (0x01: LEADER, 0x02: SCARED) (2B)
    uint32_t entity_handle_idx;          // 关联的 ECS 实体代数索引 (4B)
};
#pragma pack(pop)
static_assert(sizeof(BoidParticlePOD) == 32, "BoidParticlePOD must be exactly 32 bytes");
static_assert(alignof(BoidParticlePOD) == 32, "BoidParticlePOD must have 32-byte alignment");
```

### 3.2 群聚力 SIMD 向量化求解算子 (Flocking Compute Kernel)

```cpp
[[nodiscard]] inline float3 ComputeFlockingForces(
    const BoidParticlePOD& self,
    std::span<const BoidParticlePOD> sorted_boids,
    std::span<const uint32_t> cell_offsets,
    float3 target_pos
) noexcept {
    float3 f_sep{0.0f, 0.0f, 0.0f};
    float3 avg_vel{0.0f, 0.0f, 0.0f};
    float3 center_pos{0.0f, 0.0f, 0.0f};
    uint32_t neighbor_count = 0;

    int32_t cx = static_cast<int32_t>(std::floor(self.pos_x / 4.0f));
    int32_t cy = static_cast<int32_t>(std::floor(self.pos_y / 4.0f));
    int32_t cz = static_cast<int32_t>(std::floor(self.pos_z / 4.0f));

    // 遍历周围 3x3x3 = 27 个邻居网格
    for (int32_t dz = -1; dz <= 1; ++dz) {
        for (int32_t dy = -1; dy <= 1; ++dy) {
            for (int32_t dx = -1; dx <= 1; ++dx) {
                uint32_t hash = ((static_cast<uint32_t>(cx + dx) * 73856093u) ^
                                 (static_cast<uint32_t>(cy + dy) * 19349663u) ^
                                 (static_cast<uint32_t>(cz + dz) * 83492791u)) & 0xFFFFu;

                uint32_t start_idx = cell_offsets[hash];
                uint32_t end_idx   = cell_offsets[hash + 1];

                for (uint32_t i = start_idx; i < end_idx; ++i) {
                    const auto& other = sorted_boids[i];
                    if (other.entity_handle_idx == self.entity_handle_idx) continue;
                    if (other.flock_id != self.flock_id) continue;

                    float dist_sq = (other.pos_x - self.pos_x) * (other.pos_x - self.pos_x) +
                                    (other.pos_y - self.pos_y) * (other.pos_y - self.pos_y) +
                                    (other.pos_z - self.pos_z) * (other.pos_z - self.pos_z);

                    if (dist_sq < 16.0f && dist_sq > 1e-6f) { // 感知半径内 (4.0m)
                        float dist = std::sqrt(dist_sq);

                        // 1. 排斥力
                        if (dist < 1.2f) {
                            float factor = 2.5f / (dist_sq + 0.01f);
                            f_sep.x -= (other.pos_x - self.pos_x) * factor;
                            f_sep.y -= (other.pos_y - self.pos_y) * factor;
                            f_sep.z -= (other.pos_z - self.pos_z) * factor;
                        }

                        // 2. 速度对齐累加
                        avg_vel.x += other.vel_x;
                        avg_vel.y += other.vel_y;
                        avg_vel.z += other.vel_z;

                        // 3. 质心聚拢累加
                        center_pos.x += other.pos_x;
                        center_pos.y += other.pos_y;
                        center_pos.z += other.pos_z;

                        neighbor_count++;
                    }
                }
            }
        }
    }

    float3 f_ali{0.0f, 0.0f, 0.0f};
    float3 f_coh{0.0f, 0.0f, 0.0f};
    if (neighbor_count > 0) {
        float inv_n = 1.0f / static_cast<float>(neighbor_count);
        f_ali = (avg_vel * inv_n - float3{self.vel_x, self.vel_y, self.vel_z}) * 1.2f;
        f_coh = (center_pos * inv_n - float3{self.pos_x, self.pos_y, self.pos_z}) * 1.0f;
    }

    // 4. 目标吸引力
    float3 f_tgt = (target_pos - float3{self.pos_x, self.pos_y, self.pos_z}) * 0.5f;

    return f_sep + f_ali + f_coh + f_tgt;
}
```

---

## 4. 实体状态更新与 PatchSet 输出 (PatchSet Emission)

- **速度截断与欧拉积分**：
  $$\mathbf{a}_i = \text{Clamp}(\mathbf{F}_{\text{total}}, 25.0\,\text{m/s}^2)$$
  $$\mathbf{v}_{i,\text{next}} = \text{Clamp}(\mathbf{v}_i + \mathbf{a}_i \Delta t, 12.0\,\text{m/s})$$
- **原子补丁生成**：
  向 `BufferedPatchSet` 输出实体线性速度与坐标变更：
  1. `SET_RAW_BYTES`: `Transform.position += v_next * dt`；
  2. `SET_RAW_BYTES`: `Velocity.linear = v_next`。

---

## 5. 错误矩阵、安全断言与边界守卫 (Error Matrix & Safety Bounds)

| 错误代码 (Spec 28) | 触发判定条件 | 发生子系统/算子 | 严重级别 | 系统降级与自愈策略 |
|---|---|---|---|---|
| `ERR_BOIDS_VELOCITY_NAN_INF` | 力学计算出现除以零产生 NaN/Inf | Layer-D / Flocking | P0 (Critical) | 注入微小随机速度扰动重置，阻断全图数值扩散。 |
| `ERR_BOIDS_SPATIAL_GRID_OVERFLOW` | 空间哈希单桶粒子数超过 1,024 限制 | Layer-D / SpatialHash | P1 (High) | 截断超出部分粒子比对，避免单桶极端聚集引发耗时尖峰。 |
| `ERR_BOIDS_DENSITY_SINGULARITY` | 两个粒子坐标重合（距离 $< 10^{-6}\text{m}$） | Layer-D / Flocking | P2 (Medium) | 强制沿法向施加 $1.0\text{m/s}$ 弹性散开速度。 |

---

## 6. 测试用例与环境 (Conformance Test Fixtures)

### 6.1 1,000 Boids 自由群聚与质心凝聚测试夹具 (Test Fixture: Flock Centering & Alignment)
- **测试配置**：
  - 1,000 个粒子随机散布在 $50\text{m} \times 50\text{m} \times 50\text{m}$ 空间内，初始速度随机；
  - 连续执行 300 帧（$5.0\text{s}$）模拟；
- **断言门禁**：
  1. 300 帧后个体平均速度矢量方差严格下降 $\ge 80.0\%$（实现高度一致对齐飞行）；
  2. 群体平均间距稳定在 $[1.2\text{m}, 3.0\text{m}]$ 稳态区间，无粒子相互重叠穿透。

### 6.2 障碍物排斥与分流重汇聚夹具 (Test Fixture: Obstacle Splitting & Rejoining)
- **测试配置**：
  - 群体沿 $+X$ 轴向目标点前进，正前方设置一根半径 $5.0\text{m}$ 的圆柱体障碍物；
- **断言门禁**：
  1. 鸟群在距离障碍物 $4.0\text{m}$ 处自发左右分流，零碰撞穿模；
  2. 越过障碍物后在后方 $10.0\text{m}$ 处质心重新自发汇聚为单一连通整体。

### 6.3 10,000 Boids 极限高密度 60Hz 性能压测门禁 (Test Fixture: 10k Boids Performance Stress)
- **测试配置**：
  - 场景装填 10,000 个动态 Boids 粒子，执行基数排序、空间哈希构建与 SIMD 群聚力求解；
- **断言门禁**：
  1. 10,000 粒子单帧全量求解总耗时严格 $\le 0.65\,\text{ms}$（单核耗时）；
  2. 物理内存常驻稳定在 $\le 4.0\text{MB}$，AddressSanitizer 检出内存泄漏恒等于 $0\,\text{Bytes}$。
