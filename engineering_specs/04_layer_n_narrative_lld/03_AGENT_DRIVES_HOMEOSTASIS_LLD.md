# [WorldLoom-SPEC-LLD-N03] Layer-N 智能体生理动机稳态调节器详细设计说明书 (Agent Drives & Homeostasis - Low-Level Design)

> **文档唯一编号**：`WorldLoom-SPEC-LLD-N03`  
> **文档修订**：`v1.0.0`  
> **WorldLoom 设计依据**：`docs/design/09-character-and-agent-system.md`, `docs/design/08-narrative-llm-system.md`, `docs/design/02-five-layer-architecture.md`, `docs/design/24-rule-constraint-authority-model.md`  
> **工程依赖**：`[Ref: WorldLoom-SPEC-REQ-001 §3 FR-N03]`, `[Ref: WorldLoom-SPEC-REQ-004 §3]`, `[Ref: WorldLoom-SPEC-REQ-008 §2.1]`, `[Ref: WorldLoom-SPEC-ARCH-001 §1, §5]`, `[Ref: WorldLoom-SPEC-LLD-N01 §1~§3]`  

---

## 1. 马斯洛层级生理动机稳态调节代数模型 (Homeostasis & Maslow Priority Formalism)

### 1.1 四维动机状态向量空间 (Four-Dimensional Drive Vector Space)
在 WorldLoom 引擎内核中，每个自律智能体（Agent）维持四维连续生理稳态指标向量 $\mathbf{D} \in [0.0, 100.0]^4$：

$$\mathbf{D} = \langle D_{\text{hunger}}, D_{\text{energy}}, D_{\text{safety}}, D_{\text{social}} \rangle$$

- **状态分量取值语义**：
  - $D_{\text{hunger}}$：饥饿紧迫度（$0.0$: 极度饱食, $100.0$: 致命饥饿濒死）
  - $D_{\text{energy}}$：力竭疲劳度（$0.0$: 精力充沛, $100.0$: 深度昏迷力竭）
  - $D_{\text{safety}}$：威胁恐惧感（$0.0$: 绝对安全, $100.0$: 遭遇致命近身攻击）
  - $D_{\text{social}}$：孤独隔绝感（$0.0$: 社交充实, $100.0$: 极度精神崩溃孤立）

### 1.2 马斯洛层级严格优先律公理 (Maslow Hierarchy Invariant)
四维生理动机在竞争智能体顶层行为决策权时，遵循严格的马斯洛生存优先律：

$$\text{Safety (安全)} \succ \text{Hunger (饱腹)} \succ \text{Energy (睡眠)} \succ \text{Social (社交)}$$

- **临界警戒线与强制抢占公理（Critical Preemption Axiom）**：
  设全局临界警戒阈值为 $T_{\text{crit}} = 80.0$。
  1. 若 $D_{\text{safety}} \ge 80.0$（处于致命危险），系统**无条件强制抢占**当前一切正在进行的进食、睡眠或社交动作，立即注入逃跑或自卫战斗目标；
  2. 若 $D_{\text{safety}} < 80.0$ 且 $D_{\text{hunger}} \ge 80.0$，无条件抢占睡眠与社交，注入紧急觅食目标；
  3. 仅当高层级动机均处于安全稳态（$< 80.0$）时，低层级动机方可参与加权竞争。

---

## 2. 连续时间衰减微分方程与紧迫度评分函数 (Continuous Decay ODEs & Urgency Scoring)

### 2.1 动机时间积分递推方程 (Euler Integration ODEs)
在每个 60Hz 物理 Tick（$\Delta t = 0.016666\,\text{s}$）内，智能体生理状态向量按差分微分方程步进更新：

```cpp
void StepAgentHomeostasis(
    AgentDrivesPOD& drives,
    float activity_effort,
    float current_velocity,
    float nearby_threat_intensity,
    uint32_t nearby_allies_count,
    float dt
) noexcept {
    // 1. 饥饿递增: 基础代谢 + 动作剧烈程度消耗
    float d_hunger = (drives.metabolic_rate * (1.0f + 1.5f * activity_effort)) * dt;
    drives.hunger = std::clamp(drives.hunger + d_hunger, 0.0f, 100.0f);

    // 2. 疲劳递增: 基础消耗 + 奔跑动能损耗 (v^2)
    float d_energy = (drives.fatigue_rate * (1.0f + 0.1f * current_velocity * current_velocity)) * dt;
    drives.energy = std::clamp(drives.energy + d_energy, 0.0f, 100.0f);

    // 3. 威胁感积分: 临近敌对威胁刺激 - 随时间自然平复衰减
    float d_safety = (nearby_threat_intensity * 40.0f - 2.0f * drives.safety) * dt;
    drives.safety = std::clamp(drives.safety + d_safety, 0.0f, 100.0f);

    // 4. 孤独感积分: 缺乏同伴孤立惩罚 - 社交抚慰衰减
    float social_stimulus = (nearby_allies_count > 0) ? -3.0f * static_cast<float>(nearby_allies_count) : 0.5f;
    float d_social = social_stimulus * dt;
    drives.social = std::clamp(drives.social + d_social, 0.0f, 100.0f);
}
```

### 2.2 Sigmoidal 非线性紧迫度激活函数 (Sigmoidal Urgency Function)
当动机接近警戒线时，智能体紧迫感呈现 S 型剧烈激增：

$$\text{Urgency}(D_k) = \frac{1}{1 + \exp\left( -0.15 \cdot (D_k - 70.0) \right)} \cdot \text{Weight}_k$$

---

## 3. 动机紧迫度仲裁器与 GOAP 目标注入管线 (Urgency Arbitrator & GOAP Goal Injection)

### 3.1 目标类型枚举与仲裁器实现 (Goal Arbitration Pipeline)

```cpp
enum class GoalType : uint32_t {
    GOAL_SURVIVE_FLEE        = 0x0001, // 紧急逃生避险
    GOAL_FORAGE_FOOD         = 0x0002, // 寻觅食物进食
    GOAL_REST_SLEEP          = 0x0003, // 寻找庇护所睡眠
    GOAL_SEEK_SOCIAL_INTERACT= 0x0004, // 寻找同伴社交闲聊
    GOAL_IDLE_WANDER         = 0x0005  // 无紧迫动机随机漫步
};

[[nodiscard]] GoalType ArbitrateTopPriorityGoal(const AgentDrivesPOD& drives) noexcept {
    // 1. 马斯洛层级硬性抢占门禁 (Critical Preemption)
    if (drives.safety >= 80.0f) {
        return GoalType::GOAL_SURVIVE_FLEE;
    }
    if (drives.hunger >= 80.0f) {
        return GoalType::GOAL_FORAGE_FOOD;
    }
    if (drives.energy >= 85.0f) {
        return GoalType::GOAL_REST_SLEEP;
    }

    // 2. 正常区间: 计算各动机加权 Sigmoid 紧迫度评分
    float u_safety = 1.0f / (1.0f + std::exp(-0.15f * (drives.safety - 70.0f))) * 2.0f;
    float u_hunger = 1.0f / (1.0f + std::exp(-0.15f * (drives.hunger - 70.0f))) * 1.5f;
    float u_energy = 1.0f / (1.0f + std::exp(-0.15f * (drives.energy - 70.0f))) * 1.2f;
    float u_social = 1.0f / (1.0f + std::exp(-0.15f * (drives.social - 70.0f))) * 0.8f;

    float max_u = std::max({u_safety, u_hunger, u_energy, u_social});

    if (max_u < 0.20f) {
        return GoalType::GOAL_IDLE_WANDER; // 动机极低，处于从容闲逛状态
    }

    if (max_u == u_safety) return GoalType::GOAL_SURVIVE_FLEE;
    if (max_u == u_hunger) return GoalType::GOAL_FORAGE_FOOD;
    if (max_u == u_energy) return GoalType::GOAL_REST_SLEEP;
    return GoalType::GOAL_SEEK_SOCIAL_INTERACT;
}
```

---

## 4. 紧凑数据结构与内存布局 (Compact Memory Layout & State Vectors)

### 4.1 动机结构体 (AgentDrivesPOD: 64 Bytes)

```cpp
#pragma pack(push, 1)
struct alignas(64) AgentDrivesPOD {
    float    hunger;                 // 饥饿度 [0.0, 100.0] (4B)
    float    energy;                 // 疲劳度 [0.0, 100.0] (4B)
    float    safety;                 // 危险恐惧度 [0.0, 100.0] (4B)
    float    social;                 // 孤独度 [0.0, 100.0] (4B)
    float    metabolic_rate;         // 代谢消耗速率系数 (默认 0.02) (4B)
    float    fatigue_rate;           // 疲劳消耗速率系数 (默认 0.01) (4B)
    GoalType current_top_goal_id;    // 仲裁选出的当前顶层目标 (4B)
    float    current_goal_urgency;   // 当前目标的最终紧迫度分值 (4B)
    uint8_t  is_critical_override;   // 是否处于马斯洛强制抢占状态 (1B)
    uint8_t  reserved_flags[3];      // 对齐标志 (3B)
    uint64_t last_updated_tick;      // 最近更新的世界 Tick (8B)
    uint8_t  reserved_padding[20];   // 严格填充补齐至 64 字节 (20B)
};
#pragma pack(pop)
static_assert(sizeof(AgentDrivesPOD) == 64, "AgentDrivesPOD must be exactly 64 bytes");
static_assert(alignof(AgentDrivesPOD) == 64, "AgentDrivesPOD must align to 64 bytes");
```

---

## 5. 错误矩阵、安全断言与边界守卫 (Error Matrix & Safety Bounds)

| 错误代码 (Spec 28) | 触发判定条件 | 发生子系统/算子 | 严重级别 | 系统降级与自愈策略 |
|---|---|---|---|---|
| `ERR_DRIVES_VALUE_NAN_INF` | 动机数值积分计算产生 NaN 或 Inf | Layer-N / Homeostasis | P0 (Critical) | 算子级 `std::isnan` 拦截，强制重置为稳态基准值 50.0 并告警。 |
| `ERR_DRIVES_VALUE_OUT_OF_RANGE` | 动机数值超越 $[0.0, 100.0]$ 范围 | Layer-N / Homeostasis | P2 (Medium) | 自动通过 `std::clamp` 截断回合法边界。 |
| `ERR_DRIVES_GOAL_ARBITRATION_FAILED` | 仲裁器输出未定义的目标类型 | Layer-N / GoalArbitrator | P1 (High) | 自动降级回退至 `GOAL_IDLE_WANDER`。 |

---

## 6. 测试用例与环境 (Conformance Test Fixtures)

### 6.1 真实马斯洛层级强制抢占测试夹具 (Test Fixture: Maslow Preemption Invariant)
- **测试配置**：
  - 初始动机：$D_{\text{hunger}} = 95.0$（极度饥饿），$D_{\text{energy}} = 90.0$（极度疲劳），$D_{\text{safety}} = 20.0$；
  - 触发仲裁，此时输出 `GOAL_FORAGE_FOOD`；
  - 突发注入敌人威胁使 $D_{\text{safety}} = 85.0$（超越 80.0 警戒线）；
- **断言门禁**：
  1. 仲裁器瞬间强制抢占，输出目标立即切换为 `GOAL_SURVIVE_FLEE`，`is_critical_override == 1`；
  2. 哪怕饥饿高达 95.0，生命安全仍具有绝对优先裁决权（严格符合马斯洛第一层级）。

### 6.2 连续时间积分与 Sigmoidal 紧迫度曲线测试夹具 (Test Fixture: Sigmoid Activation)
- **测试配置**：
  - 智能体以速度 $v = 10.0\text{m/s}$ 持续奔跑 $60\text{s}$（3,600 帧物理循环）；
- **断言门禁**：
  1. 疲劳度 $D_{\text{energy}}$ 随时间按二次方动能消耗平滑单调增长；
  2. 紧迫度评分在 $D_{\text{energy}} \ge 70.0$ 时呈现陡峭 S 型激活，单次积分耗时 $\le 10.0\,\text{ns}$。

### 6.3 2,000 智能体动机连续 60Hz 步进压测门禁 (Test Fixture: 2000 Agent Drives Stress)
- **测试配置**：
  - 实例化 2,000 个活跃智能体动机数据结构（总内存常驻 $2000 \times 64\text{B} = 128\text{KB}$）；
  - 单帧执行 2,000 智能体动机积分与顶层目标仲裁；
- **断言门禁**：
  1. 2,000 智能体单帧全量积分与仲裁总耗时严格 $\le 0.15\,\text{ms}$（单核耗时）；
  2. 内存常驻稳定在 $\le 2.0\text{MB}$，零动态堆内存扩展，AddressSanitizer 检出内存泄漏恒等于 $0\,\text{Bytes}$。
