# [WorldLoom-SPEC-REQ-005] 驱动层物理环境与空间寻路功能需求规格说明书 (Driver Layer Physics, Environment & Spatial Pathfinding - Functional Requirements)

> **文档唯一编号**：`WorldLoom-SPEC-REQ-005`  
> **文档修订**：`v1.1.0`  
> **WorldLoom 设计依据**：`docs/design/07-driver-algorithm-framework.md`, `docs/design/02-five-layer-architecture.md`, `docs/design/10-sensory-layer.md`, `docs/design/14-server-and-network.md`  
> **工程依赖**：`[Ref: WorldLoom-SPEC-REQ-001 §2 AXIOM-007]`, `[Ref: WorldLoom-SPEC-REQ-001 §3 FR-D01~D06]`, `[Ref: WorldLoom-SPEC-REQ-002 §3.2]`  

---

## 1. DriverABI 沙箱接口与 ServiceCapability 动态热插拔 (DriverABI Sandbox & Capability Hot-Swap)

### 1.1 DriverABI 纯虚接口与执行上下文 (Driver Execution Context)
Layer-D 使用只读输入、候选输出和明确的模块所有权边界。执行配置按[模型执行契约](../../docs/design/07-driver-algorithm-framework.md#10-执行环境与故障边界)声明同进程、独立进程或受控运行器，以及真实权限、故障及恢复范围，组合检查按使用方需求核对。

| 原生接口 | 当前调用及布局要求 |
|---|---|
| `DriverExecutionContext` | 128 字节、64 字节对齐，携带修订、模拟步长、实体和组件只读切片及配置引用 |
| `IDriverModule` | `Initialize(DriverInitParams)`、`Step(ctx, out_patches)`、`Shutdown()` 及能力查询，Step 交付实际错误及候选补丁 |
| `BufferedPatchSet<16384>` | 线程独占候选缓冲，容量不足时返回追加失败，完整候选通过检查后采用 |

确切字段及入口见 [driver_abi.hpp](../../src/driver/include/worldloom/driver/driver_abi.hpp)和[驱动详细设计](../05_layer_d_driver_lld/01_DRIVER_ABI_SANDBOX_CONTEXT_LLD.md)。跨进程及 Wasm 绑定分别声明对应的编码、宿主导入和执行配置，布局与运行能力按实际适配核对。

### 1.2 ServiceCapability 动态路由与在线热替换 (Capability Hot-Swap)
- `DriverServiceHost::RegisterOrHotSwap` 在新实例初始化及拥有型控制块准备成功后交换活动入口，实际步骤由所选运行阶段协调。
- `ExecuteStep` 和 `AcquireActiveDriver` 通过拥有型租约保持调用寿命，旧实例在最后租约释放后关闭及销毁。模型状态转换、在途输出和世界采用按确切迁移及依赖检查处理，性能按对应固定负载目标测量。

---

## 2. 双缓冲 2D 元胞微气候物理场与微分偏微分方程 (Cellular Microclimate & PDE Propagation)

### 2.1 元胞数据结构与连续内存布局 (Cellular Grid Memory Layout)
元胞微气候场在物理服务端以 $1024 \times 1024$ 网格常驻内存，每个元胞紧凑占用 16 字节：

```cpp
struct alignas(16) CellularTile {
    float temperature;   // 当前温度 (单位: 摄氏度, 默认: 20.0f) (4B)
    float moisture;      // 地表湿度/含水量 (范围: [0.0f, 1.0f]) (4B)
    float fuel_density;  // 植被/可燃物密度 (范围: [0.0f, 1.0f]) (4B)
    float elevation;     // 地形地势高度 (单位: 米) (4B)
};
static_assert(sizeof(CellularTile) == 16, "CellularTile must be 16 bytes");

class alignas(64) DualBufferedCellularField {
public:
    static constexpr uint32_t kWidth = 1024;
    static constexpr uint32_t kHeight = 1024;
    static constexpr uint32_t kTotalCells = kWidth * kHeight;

    DualBufferedCellularField() {
        buffer_a_.resize(kTotalCells);
        buffer_b_.resize(kTotalCells);
        read_ptr_ = buffer_a_.data();
        write_ptr_ = buffer_b_.data();
    }

    [[nodiscard]] const CellularTile* ReadBuffer() const noexcept { return read_ptr_; }
    [[nodiscard]] CellularTile* WriteBuffer() noexcept { return write_ptr_; }

    void SwapBuffers() noexcept {
        std::swap(read_ptr_, write_ptr_);
    }

private:
    std::vector<CellularTile> buffer_a_;
    std::vector<CellularTile> buffer_b_;
    const CellularTile* read_ptr_;
    CellularTile* write_ptr_;
};
```

### 2.2 顺风野火燃烧扩散偏微分方程 (Wildfire Propagation PDE)
对于坐标 $(x, y)$ 处的元胞，其点燃概率 $P_{\text{ignite}}(x, y)$ 由邻域加权热辐射、风向对流投影及自身湿度联合决定：

$$P_{\text{ignite}}(x, y) = \alpha \cdot \text{Temp}(x, y) + \beta \cdot \max\left(0.0, \vec{v}_{\text{wind}} \cdot \vec{d}_{\text{neighbor}}\right) \cdot \text{Fuel}(x, y) - \gamma \cdot \text{Moisture}(x, y)$$

- **热传导扩散与耗散偏微分方程**：
  $$\frac{\partial T(x, y)}{\partial t} = D_T \nabla^2 T(x, y) - \lambda_T \left(T(x, y) - T_{\text{ambient}}\right) + \dot{Q}_{\text{combustion}}(x, y)$$
  其中拉普拉斯算子 $\nabla^2 T$ 采用 5 点离散差分格式：
  $$\nabla^2 T(x, y) \approx \frac{T(x+1, y) + T(x-1, y) + T(x, y+1) + T(x, y-1) - 4T(x, y)}{\Delta x^2}$$
- **燃烧动力学方程**：
  若元胞已处于燃烧状态，每秒燃料消耗与释热率满足：
  $$\frac{d\text{Fuel}}{dt} = -\mu_c \cdot \text{Fuel} \cdot \left(\frac{T - T_{\text{ignition}}}{T_{\text{ignition}}}\right), \quad \dot{Q}_{\text{combustion}} = \eta \cdot \left(-\frac{d\text{Fuel}}{dt}\right)$$

---

## 3. Minkowski 扫掠连续碰撞检测 (Minkowski Swept Continuous Collision Detection - CCD)

### 3.1 扫掠 AABB 连续碰撞求交推导 (Swept AABB Intersection)
设动态实体包围盒为 $A$（半尺寸为 $\vec{e}_A$），在单帧内从位置 $\vec{P}_0$ 以相对速度 $\vec{v} = \vec{v}_A - \vec{v}_B$ 运动至 $\vec{P}_0 + \vec{v} \Delta t$。静态障碍物包围盒为 $B$（中心 $\vec{P}_B$，半尺寸 $\vec{e}_B$）。

1. **Minkowski 和空间膨胀**：
   将障碍物 $B$ 沿三维坐标轴膨胀实体尺寸，得到扩展包围体 $B_{\text{exp}}$：
   $$B_{\text{exp}}.\min = \vec{P}_B - (\vec{e}_A + \vec{e}_B), \quad B_{\text{exp}}.\max = \vec{P}_B + (\vec{e}_A + \vec{e}_B)$$
2. **三维轴向进入与离开时间计算**：
   对于每个坐标轴 $k \in \{x, y, z\}$：
   $$t_{1, k} = \frac{B_{\text{exp}}.\min_k - P_{0, k}}{v_k}, \quad t_{2, k} = \frac{B_{\text{exp}}.\max_k - P_{0, k}}{v_k}$$
   $$t_{\text{enter}, k} = \min(t_{1, k}, t_{2, k}), \quad t_{\text{exit}, k} = \max(t_{1, k}, t_{2, k})$$
3. **全局碰撞进入时间（Time of Impact - TOI）**：
   $$t_{\text{enter}} = \max(t_{\text{enter}, x}, t_{\text{enter}, y}, t_{\text{enter}, z}), \quad t_{\text{exit}} = \min(t_{\text{exit}, x}, t_{\text{exit}, y}, t_{\text{exit}, z})$$
4. **有效碰撞判定准则**：
   $$0.0 \le t_{\text{enter}} \le t_{\text{exit}} \quad \land \quad t_{\text{enter}} \le 1.0$$
   若满足，则发生物理碰撞，碰撞法线 $\vec{n}$ 为进入轴对应向外单位向量。

### 3.2 碰撞响应与滑动投影向量分解 (Collision Response & Sliding Vector)
在发生碰撞时，实体在剩余时间步长 $(1.0 - t_{\text{enter}})\Delta t$ 内沿接触面切向滑动，速度分解为：

$$\vec{v}_{\text{normal}} = (\vec{v} \cdot \vec{n})\vec{n}, \quad \vec{v}_{\text{tangent}} = \vec{v} - \vec{v}_{\text{normal}}$$
$$\vec{v}_{\text{final}} = \vec{v}_{\text{tangent}} \cdot (1.0 - \mu_{\text{friction}}) - \epsilon_{\text{restitution}} \cdot \vec{v}_{\text{normal}}$$

---

## 4. NavMesh 分层动态 A* 寻路与网格阻断重路由 (Hierarchical Dynamic NavMesh Pathfinder)

### 4.1 凸多边形网格拓扑与 Portal 结构 (NavMesh Topology)

```cpp
struct NavMeshPortal {
    float left_endpoint[2];  // 共享边左端点二维坐标 (8B)
    float right_endpoint[2]; // 共享边右端点二维坐标 (8B)
    uint32_t neighbor_poly_idx; // 连通相邻多边形索引 (4B)
    uint8_t  is_blocked_flag;   // 动态阻断标记 (如起火或碎石坍塌) (1B)
    uint8_t  reserved[3];       // 对齐填充 (3B)
};

struct NavMeshPolygon {
    uint32_t poly_id;                   // 多边形唯一标识 (4B)
    float    centroid[2];               // 几何中心二维坐标 (8B)
    uint8_t  vertex_count;              // 顶点数 (3 ~ 8) (1B)
    uint8_t  portal_count;              // 连通 Portal 数量 (1B)
    uint16_t reserved;                  // 对齐 (2B)
    std::array<uint32_t, 8> vertices;   // 顶点索引数组 (32B)
    std::array<NavMeshPortal, 8> portals;// Portal 数组 (192B)
};
```

### 4.2 Funnel 漏斗算法平滑拉直 (String Pulling via Funnel Algorithm)
A* 搜索输出多边形通道序列 $[P_1, P_2, \dots, P_m]$ 后，执行严格的 Funnel 算法剔除锯齿路径点：

```cpp
// 严格 O(N) 单遍扫描漏斗平滑算法
std::vector<Vec2> StringPullFunnel(const std::vector<NavMeshPortal>& portals, Vec2 start, Vec2 end) noexcept {
    std::vector<Vec2> path;
    path.push_back(start);

    Vec2 apex = start;
    Vec2 left = portals[0].left;
    Vec2 right = portals[0].right;
    uint32_t left_idx = 0;
    uint32_t right_idx = 0;

    for (uint32_t i = 1; i < portals.size(); ++i) {
        Vec2 next_left = portals[i].left;
        Vec2 next_right = portals[i].right;

        // 缩紧右边沿
        if (CrossProduct2D(apex, right, next_right) <= 0.0f) {
            if (apex == right || CrossProduct2D(apex, left, next_right) > 0.0f) {
                right = next_right;
                right_idx = i;
            } else {
                // 漏斗相交: 拐角确认，将 left 设为新 apex
                path.push_back(left);
                apex = left;
                right = apex;
                left = next_left;
                i = left_idx;
                continue;
            }
        }

        // 缩紧左边沿
        if (CrossProduct2D(apex, left, next_left) >= 0.0f) {
            if (apex == left || CrossProduct2D(apex, right, next_left) < 0.0f) {
                left = next_left;
                left_idx = i;
            } else {
                // 漏斗相交: 拐角确认，将 right 设为新 apex
                path.push_back(right);
                apex = right;
                left = apex;
                right = next_right;
                i = right_idx;
                continue;
            }
        }
    }

    path.push_back(end);
    return path;
}
```

---

## 5. Reynolds Boids 群体协同运动力学 (Reynolds Flocking System)

### 5.1 三大核心力学向量合成方程 (Vector Composition)
对于处于活跃视口内的 NPC 实体 $i$，在空间网格邻域半径 $R_{\text{flock}} = 15.0\text{m}$ 内计算协同力：

$$\vec{F}_{\text{total}}(i) = w_s \cdot \vec{F}_{\text{separation}}(i) + w_a \cdot \vec{F}_{\text{alignment}}(i) + w_c \cdot \vec{F}_{\text{cohesion}}(i) + w_o \cdot \vec{F}_{\text{obstacle}}(i)$$

1. **分离力（Separation - 规避拥挤）**：
   $$\vec{F}_{\text{separation}}(i) = \sum_{j \in \mathcal{N}(i)} \frac{\vec{P}_i - \vec{P}_j}{\|\vec{P}_i - \vec{P}_j\|^2}$$
2. **对齐力（Alignment - 速度匹配）**：
   $$\vec{F}_{\text{alignment}}(i) = \left( \frac{1}{|\mathcal{N}(i)|} \sum_{j \in \mathcal{N}(i)} \vec{v}_j \right) - \vec{v}_i$$
3. **凝聚力（Cohesion - 群体中心靠拢）**：
   $$\vec{F}_{\text{cohesion}}(i) = \left( \frac{1}{|\mathcal{N}(i)|} \sum_{j \in \mathcal{N}(i)} \vec{P}_j \right) - \vec{P}_i$$
- **权重配额**：$w_s = 1.50$, $w_a = 1.00$, $w_c = 0.80$, $w_o = 2.50$；合力通过 $\min(\|\vec{F}\|, F_{\max})$ 进行加速度限幅。

---

## 6. 前置/后置条件、错误矩阵与自愈策略 (Pre/Post Conditions & Error Matrix)

| 错误代码 (Spec 28) | 触发前置判定条件 | 发生子系统/算子 | 严重级别 | 系统降级与自愈策略 |
|---|---|---|---|---|
| `ERR_DRIVER_EXECUTION_TIMEOUT` | 本参考配置单物理帧 Layer-D 耗时超过 7.50ms | Layer-D / Scheduler | P1 (High) | 记录实际阶段，节奏、步长及表示调整核对时间、误差、依赖和保留查询，关键结算按有效边界及恢复政策处理。 |
| `ERR_CELLULAR_BUFFER_DESYNC` | 双缓冲读写指针发生内存重叠或空指针 | Layer-D / Microclimate | P0 (Critical) | 原子重置双缓冲指针至基准内存块，记录 P0 级内存告警。 |
| `ERR_CCD_DEGENERATE_RAY` | 实体相对速度向量为 NaN 或无穷大 | Layer-D / SweptCCD | P1 (High) | 算子级重置速度为零向量 $\vec{0}$，保持当前坐标原位，阻止数值污染扩散。 |
| `ERR_NAVMESH_UNREACHABLE_NODE` | 寻路起点或终点位于全封闭孤岛 Mesh | Layer-D / Pathfinder | P2 (Medium) | 投影目标坐标至最近合法多边形边缘，返回局部可达截断路径。 |
| `ERR_CAPABILITY_NOT_FOUND` | 请求的热插拔驱动能力标识未注册 | Layer-D / Router | P1 (High) | 拒绝切换请求，保持当前稳定基线驱动实例继续执行。 |

---

## 7. 测试用例与环境 (Conformance Test Fixtures)

### 7.1 真实元胞野火顺风扩散 100 Tick 差分守恒测试 (Test Fixture: Wildfire Propagation)
- **测试配置**：
  - 在 $1024 \times 1024$ 真实元胞场中，中心点 $(512, 512)$ 注入点火源（$T = 600.0^\circ\text{C}$）；
  - 设置恒定东风 $\vec{v}_{\text{wind}} = (5.0\text{m/s}, 0.0\text{m/s})$；
- **断言门禁**：
  1. 100 个物理 Tick 连续迭代后，东侧着火元胞数量严格大于西侧着火元胞数量至少 3.0 倍；
  2. 双缓冲读写指针交换 100 次无任何内存泄漏，单 Tick 元胞全网格更新耗时严格 $\le 2.0\text{ms}$。

### 7.2 真实 Minkowski Swept CCD 高速穿模拦截夹具 (Test Fixture: Anti-Tunneling)
- **测试配置**：
  - 静态障碍物厚度为 $0.1\text{m}$（超薄墙体）；
  - 实体以超高速 $v = 1200.0\text{m/s}$（单帧跨度 $20.0\text{m}$，远超墙体厚度）垂直穿向墙体；
- **断言门禁**：
  1. `SweptAABB` 严格命中碰撞，返回进入时间 $t_{\text{enter}} \in [0.0, 1.0]$；
  2. 碰撞响应后实体最终位置停留在墙体表面法线外侧，穿模发生率恒等于 $0.0\%$。

### 7.3 真实 2,000 活跃物理实体 NavMesh + CCD + Boids 综合压测 (Test Fixture: 2000 Entity Physics Stress)
- **测试配置**：
  - 实例化 2,000 个在视口内运动的真实物理实体；
  - 并发执行 Minkowski CCD、NavMesh Funnel 寻路与 Boids 群聚计算；
- **断言门禁**：
  1. 2,000 实体综合物理单帧总耗时严格 $\le 5.50\text{ms}$（单核耗时）；
  2. 内存常驻占用严格 $\le 48.0\text{MB}$，零动态堆分配，AddressSanitizer 检出内存泄漏 0 字节。
