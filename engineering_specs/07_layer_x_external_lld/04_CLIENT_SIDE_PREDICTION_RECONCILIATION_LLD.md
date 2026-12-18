# [WorldLoom-SPEC-LLD-X04] Layer-X 客户端预测 (CSP) 与权威对齐状态回滚重放详细设计说明书 (Client-Side Prediction & Reconciliation - Low-Level Design)

> **文档唯一编号**：`WorldLoom-SPEC-LLD-X04`  
> **文档修订**：`v1.0.0`  
> **WorldLoom 设计依据**：`docs/design/14-server-and-network.md`, `docs/design/26-protocol-normative-specification.md`, `docs/design/03-kernel-world-algebra.md`, `docs/design/02-five-layer-architecture.md`  
> **工程依赖**：`[Ref: WorldLoom-SPEC-REQ-001 §3 FR-X03]`, `[Ref: WorldLoom-SPEC-REQ-007 §4]`, `[Ref: WorldLoom-SPEC-REQ-008 §1.1, §2.1]`, `[Ref: WorldLoom-SPEC-ARCH-001 §1, §5]`, `[Ref: WorldLoom-SPEC-ICD-001 §1~§4]`, `[Ref: WorldLoom-SPEC-ICD-002 §1~§3]`, `[Ref: WorldLoom-SPEC-LLD-X01 §1~§3]`, `[Ref: WorldLoom-SPEC-LLD-X03 §1~§4]`  

---

## 1. 客户端预测 (CSP) 与服务端权威状态重放代数模型 (CSP Algebraic Replay Formalism)

### 1.1 预测前向推进与权威对齐公理 (Prediction & Reconciliation Invariants)
在存在网络往返时延（$\text{RTT} \in [50\text{ms}, 200\text{ms}]$）的多人在线环境中，客户端为了消除操作迟滞，必须在本地即时执行物理预测；当接收到服务端的权威快照时，执行状态重对齐：

```
[ 客户端本地输入产生 (u_t) ] ──► 立即本地物理推进: S^(t+1) = f_physics(S^(t), u_t) ──► 存入输入环 InputRing
                                                          │
   收到服务端权威快照 S_server(t_auth) ◄──────────────────────┘
                   │
                   ▼ 判定预测误差: E_drift = ||S^(t_auth) - S_server(t_auth)||
   +───────────────┴──────────────────────────────────────────+
   │ 若 E_drift <= 0.05m: 预测完全一致 ──► 仅清除已确认的旧输入 (O(1) 释放)
   │ 若 E_drift > 0.05m: 发生预测分歧 ──► 触发状态回滚与链式重放:
   │    1. 强制回滚物理状态: S_logic <- S_server(t_auth)
   │    2. 重新按序应用未确认输入: S_logic <- 重放 (u_{t_auth+1} ... u_{t_curr})
   │    3. 视觉平滑偏移: D_visual <- S_old_pred - S_logic (指数衰减消除瞬移)
   +──────────────────────────────────────────────────────────+
```

---

## 2. 输入缓冲环与状态历史定长滑动窗口 (Input Ring & State History Buffer)

### 2.1 紧凑输入帧与状态记录结构体 (ClientInputFramePOD: 32 Bytes)

```cpp
#pragma pack(push, 1)
struct alignas(32) ClientInputFramePOD {
    uint32_t input_sequence_id;          // 客户端输入单调序号 (4B)
    uint32_t client_tick;                // 输入采样的客户端 Tick (4B)
    float    move_intent_x;              // X 轴移动意图矢量 [-1.0, 1.0] (4B)
    float    move_intent_y;              // Y 轴移动意图矢量 [-1.0, 1.0] (4B)
    uint32_t action_button_mask;         // 技能/跳跃按键位掩码 (4B)
    float    facing_angle_rad;           // 视角朝向弧度 (4B)
    uint64_t client_timestamp_ns;        // 采样高精单调时戳 (8B)
};
static_assert(sizeof(ClientInputFramePOD) == 32, "ClientInputFramePOD must be 32 bytes");

struct alignas(32) PredictedStateHistoryPOD {
    uint32_t input_sequence_id;          // 对应应用后的输入序号 (4B)
    float    predicted_pos[3];           // 预测出的三维空间坐标 (12B)
    float    predicted_vel[3];           // 预测出的三维速度矢量 (12B)
    uint32_t state_flags;                // 预测出的状态位 (在地面/受击等) (4B)
};
static_assert(sizeof(PredictedStateHistoryPOD) == 32, "PredictedStateHistoryPOD must be 32 bytes");
#pragma pack(pop)
```

---

## 3. 视觉误差平滑与解耦衰减模型 (Visual Smoothing & Error Decoupling)

为了杜绝因服务端回滚纠偏导致玩家屏幕发生突兀的“瞬移拉扯”（Rubberbanding / Snapping），WorldLoom 采用逻辑物理与表现渲染严格解耦方案：

$$\mathbf{P}_{\text{render}}(t) = \mathbf{P}_{\text{logic}}(t) + \mathbf{D}_{\text{visual}}(t)$$

$$\frac{d\mathbf{D}_{\text{visual}}}{dt} = -\lambda \cdot \mathbf{D}_{\text{visual}} \implies \mathbf{D}_{\text{visual}}(t + \Delta t) = \mathbf{D}_{\text{visual}}(t) \cdot \exp(-\lambda \cdot \Delta t)$$

- **平滑阻尼常数公理**：$\lambda = 15.0\,\text{s}^{-1}$（视觉误差在约 $0.15\text{s}$ 内平滑衰减至 0，人眼完全无法察觉位置跳变）。

---

## 4. 客户端回滚与重放核心算法实现 (Reconciliation Implementation)

```cpp
template <size_t kRingCapacity = 128>
class ClientPredictionEngine {
public:
    ClientPredictionEngine() : unacked_count_(0), head_(0), tail_(0) {}

    // 收到服务端权威对齐包时触发回滚纠偏
    [[nodiscard]] bool ReconcileAuthoritativeState(
        uint32_t acked_input_seq,
        const float3& auth_pos,
        const float3& auth_vel,
        float3& out_current_logic_pos,
        float3& out_visual_error_offset
    ) noexcept {
        // 1. 查找历史预测记录
        int32_t match_idx = -1;
        for (size_t i = 0; i < unacked_count_; ++i) {
            size_t idx = (head_ + i) % kRingCapacity;
            if (state_history_[idx].input_sequence_id == acked_input_seq) {
                match_idx = static_cast<int32_t>(idx);
                break;
            }
        }

        if (match_idx == -1) return false; // 过于陈旧的包

        // 2. 计算预测误差
        const auto& hist = state_history_[match_idx];
        float dx = hist.predicted_pos[0] - auth_pos.x;
        float dy = hist.predicted_pos[1] - auth_pos.y;
        float dz = hist.predicted_pos[2] - auth_pos.z;
        float err_sq = dx * dx + dy * dy + dz * dz;

        // 3. 清理已确认的旧输入
        while (unacked_count_ > 0 && input_ring_[head_].input_sequence_id <= acked_input_seq) {
            head_ = (head_ + 1) % kRingCapacity;
            unacked_count_--;
        }

        // 若误差极小 (<= 0.05m)，视为预测精准，无需物理回滚
        if (err_sq <= 0.0025f) {
            return true;
        }

        // 4. 触发物理状态回滚与链式重放 (Rollback & Replay)
        float3 curr_pos = auth_pos;
        float3 curr_vel = auth_vel;

        for (size_t i = 0; i < unacked_count_; ++i) {
            size_t ring_idx = (head_ + i) % kRingCapacity;
            const auto& input = input_ring_[ring_idx];

            // 重新执行轻量刚体物理步进算子
            curr_vel.x = input.move_intent_x * 6.0f;
            curr_vel.y = input.move_intent_y * 6.0f;
            curr_pos.x += curr_vel.x * 0.016666f;
            curr_pos.y += curr_vel.y * 0.016666f;

            // 更新历史预测缓存
            state_history_[ring_idx].predicted_pos[0] = curr_pos.x;
            state_history_[ring_idx].predicted_pos[1] = curr_pos.y;
            state_history_[ring_idx].predicted_pos[2] = curr_pos.z;
        }

        // 5. 注入视觉平滑偏移
        out_visual_error_offset.x = dx;
        out_visual_error_offset.y = dy;
        out_visual_error_offset.z = dz;
        out_current_logic_pos = curr_pos;

        return true;
    }

private:
    std::array<ClientInputFramePOD, kRingCapacity> input_ring_;
    std::array<PredictedStateHistoryPOD, kRingCapacity> state_history_;
    size_t unacked_count_;
    size_t head_;
    size_t tail_;
};
```

---

## 5. 错误矩阵、安全断言与边界守卫 (Error Matrix & Safety Bounds)

| 错误代码 (Spec 28) | 触发判定条件 | 发生子系统/算子 | 严重级别 | 系统降级与自愈策略 |
|---|---|---|---|---|
| `ERR_CSP_INPUT_RING_OVERFLOW` | 未确认输入超过 128 槽位容量（延迟 $> 2.1\text{s}$）| Layer-X / Prediction | P1 (High) | 强制清空旧输入并硬重置为最新服务端权威状态。 |
| `ERR_CSP_AUTHORITATIVE_DESYNC_FATAL` | 预测误差 $> 10.0\text{m}$（严重非法位置突变）| Layer-X / Reconcile | P0 (Critical) | 判定客户端物理异常，强制瞬移拉回服务端坐标并告警。 |
| `ERR_CSP_REPLAY_FRAME_COUNT_EXCEEDED`| 单帧重放帧数超过 64 帧 | Layer-X / Replay | P1 (High) | 截断重放过程，分帧分摊计算负载。 |

---

## 6. 测试用例与环境 (Conformance Test Fixtures)

### 6.1 100ms 延迟无碰撞线性移动完美预测测试夹具 (Test Fixture: Zero-Drift Linear CSP)
- **测试配置**：
  - 客户端按 $6.0\text{m/s}$ 直线匀速奔跑，模拟 100ms 网络 RTT（延迟 6 帧确认）；
- **断言门禁**：
  1. 服务端权威快照返回时，预测误差 $\mathbf{E}_{\text{drift}} \equiv 0.0\,\text{m}$；
  2. 触发快速路径跳过回滚，单次对齐验证耗时 $\le 5.0\,\text{ns}$。

### 6.2 遭遇障碍物阻挡回滚与指数衰减平滑夹具 (Test Fixture: Obstacle Rollback Smoothing)
- **测试配置**：
  - 客户端本地预测穿墙，但服务端判定在第 3 帧撞墙阻挡（$X = 5.0\text{m}$）；
  - 收到第 3 帧权威快照时触发回滚；
- **断言门禁**：
  1. 逻辑坐标瞬时精准纠正回 $X = 5.0\,\text{m}$；
  2. 注入视觉平滑偏移量 $\mathbf{D}_{\text{visual}}$ 并在 10 帧内（$0.16\text{s}$）平滑指数归零，渲染表现零画面跳变。

### 6.3 1,000 客户端并发 CSP 回滚重放压测门禁 (Test Fixture: 1000 Clients Replay Stress)
- **测试配置**：
  - 1,000 个客户端并发遭遇网络抖动并触发平均 15 帧的未决物理重放；
- **断言门禁**：
  1. 1,000 客户端全量回滚重放总耗时严格 $\le 0.40\,\text{ms}$（单核耗时）；
  2. 物理内存常驻稳定在 $\le 4.0\text{MB}$，AddressSanitizer 检出内存泄漏恒等于 $0\,\text{Bytes}$。
