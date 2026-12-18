# [WorldLoom-SPEC-LLD-K07] Layer-K M1 宏观常微分方程求解器详细设计说明书 (M1 Macro ODE Differential Solver - Low-Level Design)

> **文档唯一编号**：`WorldLoom-SPEC-LLD-K07`  
> **文档修订**：`v1.1.0`  
> **WorldLoom 设计依据**：`docs/design/05-world-materialization.md`, `docs/design/06-runtime-scheduler.md`, `docs/design/03-kernel-world-algebra.md`, `docs/design/07-driver-algorithm-framework.md`  
> **工程依赖**：`[Ref: WorldLoom-SPEC-REQ-001 §3 FR-K08]`, `[Ref: WorldLoom-SPEC-REQ-003 §5]`, `[Ref: WorldLoom-SPEC-REQ-008 §1.1, §2.1]`, `[Ref: WorldLoom-SPEC-ARCH-001 §1, §3]`  

---

## 1. M1 宏观连续介质状态空间与数学建模 (M1 Continuum State Space & ODE Formalism)

### 1.1 宏观状态向量形式化 (State Vector Formulation)
本参考模型对满足具象化保留契约的生态区域采用连续介质场演化。选择区域时检查身份、义务、关系、查询和误差要求，空间可见性参与调度。其他题材和领域由世界选择相应模型。本文参考区域 $R_k$ 维护连续状态向量 $\mathbf{X} \in \mathbb{R}^8$。

$$\frac{d\mathbf{X}}{dt} = \mathbf{F}(\mathbf{X}, t, \mathbf{\Theta}_{\text{env}})$$

- **变量空间分量映射**：
  - $X_0$：植被与森林生物量密度（$\text{kg/m}^2$）
  - $X_1$：草食动物种群总质量（$\text{Prey Mass}$）
  - $X_2$：肉食捕食者种群总质量（$\text{Predator Mass}$）
  - $X_3$：地表有效淡水蓄积量（$\text{m}^3$）
  - $X_4$：宏观聚落人口总数（$\text{Population}$）
  - $X_5$：易感人群比例 $S$ / 感染人群比例 $I$
  - $X_6$：聚落粮食与经济资本储备（$\text{Wealth Index}$）
  - $X_7$：环境污染与野火焦炭浓度（$\text{Toxicity Index}$）

### 1.2 核心宏观差分/常微分方程组 (Core Macro ODE Equations)

1. **广义 Lotka-Volterra 生态捕食微分方程**：
   $$\frac{dX_1}{dt} = r_1 X_1 \left( 1 - \frac{X_1}{K(X_0, X_3)} \right) - a X_1 X_2$$
   $$\frac{dX_2}{dt} = -d_2 X_2 + e a X_1 X_2$$
2. **植被光合与水文消耗补给方程**：
   $$\frac{dX_0}{dt} = \alpha_0 X_0 \cdot \frac{X_3}{K_w + X_3} \cdot \Theta_{\text{sunlight}} - \beta_{\text{graze}} X_1 - \gamma_{\text{fire}} X_7$$
   $$\frac{dX_3}{dt} = \Theta_{\text{rainfall}} - E_{\text{evap}}(\Theta_{\text{temp}}, X_3) - \mu_{\text{plant}} X_0$$

---

## 2. 0.1Hz 定时调度与经典 4 阶 Runge-Kutta (RK4) 积分管线 (0.1Hz Timer & RK4 Solver)

### 2.1 Multi-Rate 分层调度时序 (0.1Hz Timer Invariants)
- **调度周期**：M1 求解器严格每 $600$ 个权威物理 Tick（即 $10.0\text{s}$）触发一次求解，单次宏观步长 $\Delta t_{\text{macro}} = 10.0\,\text{s}$；
- **异步求解线程**：在 Background Worker 线程池并发执行 4,096 宏观区域的 RK4 积分，计算耗时严格控制在 $\le 0.50\text{ms}$ 以内，不抢占 60Hz 物理主线程算力。

### 2.2 经典 4 阶 Runge-Kutta (RK4) 形式化递推实现 (RK4 C++20 Implementation)

```cpp
using StateVec8 = std::array<float, 8>;
using EnvParamVec4 = std::array<float, 4>;

// 导数计算函数 F(X, env)
[[nodiscard]] StateVec8 EvaluateODEDerivatives(
    const StateVec8& X,
    const EnvParamVec4& env
) noexcept {
    StateVec8 dX_dt{};

    float temp = env[0];
    float rain = env[1];
    float sun  = env[2];

    // X[0]: 植被, X[1]: 猎物, X[2]: 捕食者, X[3]: 水源
    float K_prey = std::max(10.0f, X[0] * 5.0f + X[3] * 2.0f);
    
    // d(植被)/dt
    dX_dt[0] = 0.05f * X[0] * (X[3] / (100.0f + X[3])) * sun - 0.02f * X[1] - 0.001f * X[7];
    // d(猎物)/dt
    dX_dt[1] = 0.08f * X[1] * (1.0f - X[1] / K_prey) - 0.005f * X[1] * X[2];
    // d(捕食者)/dt
    dX_dt[2] = -0.04f * X[2] + 0.002f * X[1] * X[2];
    // d(水源)/dt
    dX_dt[3] = rain * 10.0f - (0.01f * temp * X[3]) - 0.005f * X[0];

    // 其余分量导数计算略...
    return dX_dt;
}

// 严格 4 阶 Runge-Kutta 步进算子 (局部截断误差 O(Δt^5))
[[nodiscard]] StateVec8 SolveRK4Step(
    const StateVec8& X_n,
    const EnvParamVec4& env,
    float dt
) noexcept {
    // 1. k1 = F(X_n)
    StateVec8 k1 = EvaluateODEDerivatives(X_n, env);

    // 2. k2 = F(X_n + 0.5 * dt * k1)
    StateVec8 X_k2{};
    for (size_t i = 0; i < 8; ++i) X_k2[i] = X_n[i] + 0.5f * dt * k1[i];
    StateVec8 k2 = EvaluateODEDerivatives(X_k2, env);

    // 3. k3 = F(X_n + 0.5 * dt * k2)
    StateVec8 X_k3{};
    for (size_t i = 0; i < 8; ++i) X_k3[i] = X_n[i] + 0.5f * dt * k2[i];
    StateVec8 k3 = EvaluateODEDerivatives(X_k3, env);

    // 4. k4 = F(X_n + dt * k3)
    StateVec8 X_k4{};
    for (size_t i = 0; i < 8; ++i) X_k4[i] = X_n[i] + dt * k3[i];
    StateVec8 k4 = EvaluateODEDerivatives(X_k4, env);

    // 5. X_{n+1} = X_n + (dt / 6) * (k1 + 2*k2 + 2*k3 + k4)
    StateVec8 X_next{};
    for (size_t i = 0; i < 8; ++i) {
        X_next[i] = X_n[i] + (dt / 6.0f) * (k1[i] + 2.0f * k2[i] + 2.0f * k3[i] + k4[i]);
        X_next[i] = std::max(0.0f, X_next[i]); // 物理非负边界约束
    }

    return X_next;
}
```

---

## 3. 紧凑连续数据结构与内存布局 (Compact Memory Layout & State Vectors)

### 3.1 宏观区域数据结构 (M1MacroRegionPOD: 64 Bytes)

```cpp
#pragma pack(push, 1)
struct alignas(64) M1MacroRegionPOD {
    uint32_t     region_id;              // 宏观网格区域 ID (0 ~ 4095) (4B)
    uint32_t     last_solved_macro_tick; // 最近求解的宏观时钟 (4B)
    StateVec8    state_vector;           // 8 维连续物理状态向量 (32B)
    EnvParamVec4 env_parameters;         // 4 维微气候环境变量 (16B)
    uint32_t     flags;                  // 区域标志位 (4B)
    uint32_t     reserved_padding;       // 对齐填充 (4B)
};
#pragma pack(pop)
static_assert(sizeof(M1MacroRegionPOD) == 64, "M1MacroRegionPOD must be exactly 64 bytes");
static_assert(alignof(M1MacroRegionPOD) == 64, "M1MacroRegionPOD must align to 64 bytes");
```

---

## 4. 双向具象化/抽象化质量守恒算子 (Bidirectional Materialization Bridge)

- **M1 $\to$ M4 具象化法则（Refine Materialization）**：  
  当查询或因果需求需要细节时，依据区域已确定的身份、历史、义务和残留记录构造候选细节。参考生态模型可从未分配猎物质量中计算 $N_{\text{spawn}} = \lfloor X_1 / M_{\text{unit}} \rfloor$，检查候选后共同采用实体与质量转移。
  $$X_1 \leftarrow X_1 - N_{\text{spawn}} \cdot M_{\text{unit}}$$
- **M4 $\to$ M1 抽象化法则（Abstract Dematerialization）**：  
  仅在保留查询、身份、关系、行动与义务等契约成立时转换。先保存稳定身份、进行中工作、历史与必要残留，采用有效转换后回收可回收的局部细节存储。参考生态模型将本次可归并质量 $M_{\text{entity}}$ 转回宏观账户。
  $$X_1 \leftarrow X_1 + M_{\text{entity}}$$
- **本模型的转换守恒条件**：
  单次转换满足 $\Delta \text{Mass}_{\text{macro}} + \Delta \text{Mass}_{\text{discrete}} = 0 \pm 10^{-6}$。生长、消耗及跨区转移分别按模型记录来源和去向。转换失败保留原有效边界。

---

## 5. 错误矩阵、安全断言与边界守卫 (Error Matrix & Safety Bounds)

| 错误代码 (Spec 28) | 触发判定条件 | 发生子系统/算子 | 严重级别 | 系统降级与自愈策略 |
|---|---|---|---|---|
| `ERR_M1_STATE_NAN_INF_DETECTED` | 积分候选包含非有限值 | Layer-K / ODESolver | P0 (Critical) | 拒绝该候选，保留最后有效边界，返回模型、输入与具体失败。 |
| `ERR_M1_CONSERVATION_VIOLATION` | 转换偏差超过模型声明的容差 | Layer-K / Bridge | P1 (High) | 拒绝本次转换，保留原状态及质量账户，修正模型或输入后重试。 |
| `ERR_M1_SOLVER_STEP_DIVERGENCE` | 候选超越本模型有效域或误差预算 | Layer-K / ODESolver | P1 (High) | 在预算和期限允许时细分步长重新计算，仍失败则保留最后有效边界并返回恢复条件。 |
| `ERR_M1_REGION_INDEX_OUT_OF_BOUNDS` | 区域查询索引 `region_id >= 4096` | Layer-K / Grid | P0 (Critical) | 拦截指针越界，返回错误码。 |

---

## 6. 测试用例与环境 (Conformance Test Fixtures)

### 6.1 生态模型的积分精度与有效域
- **测试配置**：
  - 初始条件：$X_1(0) = 100.0$（猎物）, $X_2(0) = 20.0$（捕食者），关闭环境扰动；
  - 连续执行 100 步 RK4 积分（对应模拟时长 $1000\text{s}$）；
- **断言门禁**：
  1. 与同一模型及输入的高精度参考解比较，记录轨迹误差并满足所选模型声明的容差。
  2. 候选满足有限性、取值域及所声明的不变量。触发误差或步长失败时核对拒绝、细分和恢复路径。

### 6.2 4,096 宏观区域并发求解压测门禁 (Test Fixture: 4096 Regions RK4 Stress)
- **测试配置**：
  - 装填 4,096 个真实宏观区域连续状态块（总内存 $256\text{KB}$）；
  - Background Worker 线程池并发执行 4,096 区域的单步 RK4 求解；
- **断言门禁**：
  1. 全量 4,096 区域单步求解总耗时严格 $\le 0.50\,\text{ms}$（单核耗时）；
  2. 物理内存常驻稳定在 $\le 1.0\text{MB}$，AddressSanitizer 检出内存泄漏恒等于 $0\,\text{Bytes}$。

### 6.3 M1 $\leftrightarrow$ M4 具象化/抽象化质量守恒夹具 (Test Fixture: Materialization Conservation)
- **测试配置**：
  - 宏观猎物质量 $X_1 = 500.0\text{kg}$；调用具象化生成 5 只 $100.0\text{kg}$ 鹿实体；
  - 其中 1 只被捕杀并将 $100.0\text{kg}$ 转入模型声明的消耗账户，其余 4 只满足保留契约后抽象化；
- **断言门禁**：
  1. 回收后宏观区域 $X_1$ 严格等于 $400.0\text{kg}$（误差 $< 10^{-6}\text{kg}$）；
  2. 全程质量来源和去向可对账，句柄分配与回收无泄漏，已确定身份及必要历史仍可查询。
  3. 为其中一只动物增加远端义务或唯一身份，检查转换保留这些信息，无法满足契约时拒绝转换。
