# [WorldLoom-SPEC-QA-002] 混沌工程与故障注入自动化测试套件详细设计说明书 (Chaos Engineering & Fault Injection Test Suite - Specification)

> **文档唯一编号**：`WorldLoom-SPEC-QA-002`  
> **文档修订**：`v1.0.0`  
> **WorldLoom 设计依据**：`docs/design/16-observability-benchmark-security.md`, `docs/design/14-server-and-network.md`, `docs/design/15-persistence-replay-versioning.md`, `docs/design/02-five-layer-architecture.md`  
> **工程依赖**：`[Ref: WorldLoom-SPEC-REQ-002 §4 FLT-001~016]`, `[Ref: WorldLoom-SPEC-REQ-008 §1.1, §2.1]`, `[Ref: WorldLoom-SPEC-ARCH-001 §1, §5]`, `[Ref: WorldLoom-SPEC-ICD-007 §1~§4]`, `[Ref: WorldLoom-SPEC-LLD-X05 §1~§4]`, `[Ref: WorldLoom-SPEC-LLD-K08 §1~§4]`, `[Ref: WorldLoom-SPEC-QA-001 §1~§4]`  

---

## 1. 系统韧性公理与故障注入代数模型 (System Resilience Axioms & Fault Injection Algebra)

### 1.1 故障扰动算子与自愈收敛方程 (Self-Healing Convergence Invariant)
根据 WorldLoom 系统故障模型（Spec 02 §5 FLT-001~016），系统在遭遇外部硬件故障与网络不可靠扰动时，其状态转移函数被扩展为带扰动动力学模型：

$$\mathcal{S}_{t+1} = \mathcal{F}_{\text{engine}}(\mathcal{S}_t) \oplus \mathbf{\delta}_{\text{fault}}(t)$$

- **自愈收敛性定理（Self-Healing Theorem）**：  
  设系统在时刻 $t_{\text{fault}}$ 被注入单点故障 $\mathbf{\delta} \in \{\text{NET\_DROP}, \text{IO\_FAIL}, \text{MEM\_CORRUPT}, \text{NODE\_KILL}\}$，在故障持续时间 $T_{\text{dur}}$ 结束后，系统必须在最大自愈窗口 $T_{\text{heal}} \le 1.0\,\text{s}$（60 个物理 Ticks）内自动收敛回到稳态吸引子，且全局不可变事实与因果偏序不变：
  $$\lim_{t \to t_{\text{fault}} + T_{\text{dur}} + T_{\text{heal}}} \|\mathcal{S}_{\text{actual}}(t) - \mathcal{S}_{\text{stable}}(t)\| \equiv 0, \quad \text{ConsistencyInvariant}(\mathcal{S}) \equiv 1$$

```
+───────────────────────────────────────────────────────────────────────────────────────────────────+
|               混沌工程自动化故障注入矩阵 (覆盖 FLT-001 ~ FLT-016 全故障谱系)                        |
|   1. 网络混沌 (NetEm): 50% 丢包 / 500ms 抖动 / 单向断网 ──► 验证 CSP 回滚与 2PC 边界自愈           |
|   2. 存储混沌 (DiskChaos): EIO 注入 / 磁盘已满 / WAL 扇区翻转 ──► 验证 OCC 回滚与 WAL 崩溃恢复     |
|   3. 运行时混沌 (SandboxChaos): Fuel 耗尽死循环 / 只读内存写 ──► 验证 0ms 隔离与降级安全网          |
|   4. 进程混沌 (ProcessChaos): SIGKILL 瞬间崩溃 / Split-Brain ──► 验证 500ms 超时回滚与零幽灵残留    |
+───────────────────────────────────────────────────────────────────────────────────────────────────+
```

---

## 2. 四大核心混沌故障注入算子实现 (Four Core Chaos Injection Operators)

### 2.1 网络混沌与 POSIX 存储注入算子 (Network & Storage Injector)

```cpp
enum class ChaosFaultType : uint16_t {
    FAULT_NET_PACKET_DROP   = 0x0001, // 网络数据包随机丢弃
    FAULT_NET_LATENCY_JITTER= 0x0002, // 网络延迟与乱序注入
    FAULT_DISK_IO_ERROR     = 0x0003, // POSIX pwrite 模拟 EIO 故障
    FAULT_DISK_FULL_ENOSPC  = 0x0004, // 磁盘空间耗尽模拟 ENOSPC
    FAULT_WASM_FUEL_EXHAUST = 0x0005, // 动态驱动死循环消耗 Fuel
    FAULT_NODE_CRASH_KILL   = 0x0006  // 分片节点进程 SIGKILL 强杀
};

#pragma pack(push, 1)
struct alignas(64) ChaosFaultProfilePOD {
    ChaosFaultType fault_type;           // 故障类型枚举 (2B)
    uint16_t       target_subsystem_id;  // 注入目标子系统 (2B)
    uint32_t       trigger_start_tick;   // 故障激活世界 Tick (4B)
    uint32_t       duration_ticks;       // 故障持续物理 Tick 数 (4B)
    float          probability_rate;     // 触发概率 [0.0, 1.0] (如丢包率) (4B)
    float          latency_jitter_ms;    // 延迟抖动均值 (4B)
    int32_t        injected_errno;       // 注入的 POSIX 错误代码 (4B)
    uint8_t        reserved_padding[40]; // 严格填充补齐至 64 字节 (40B)
};
static_assert(sizeof(ChaosFaultProfilePOD) == 64, "ChaosFaultProfilePOD must be 64 bytes");
static_assert(alignof(ChaosFaultProfilePOD) == 64, "ChaosFaultProfilePOD must have 64-byte alignment");
#pragma pack(pop)
```

---

## 3. 混沌测试用例执行器与度量判定流水线 (Chaos Runner & Metrics Evaluation)

```cpp
class ChaosTestHarnessRunner {
public:
    ChaosTestHarnessRunner() : active_injections_count_(0) {}

    // 网络层拦截门禁 (根据混沌配置决定是否丢包或延时)
    [[nodiscard]] bool InterceptOutboundPacket(uint32_t packet_seq, uint32_t current_tick) noexcept {
        for (size_t i = 0; i < active_injections_count_; ++i) {
            const auto& prof = active_profiles_[i];
            if (current_tick >= prof.trigger_start_tick && 
                current_tick < prof.trigger_start_tick + prof.duration_ticks) {
                
                if (prof.fault_type == ChaosFaultType::FAULT_NET_PACKET_DROP) {
                    float rand_val = static_cast<float>(rand() % 1000) / 1000.0f;
                    if (rand_val < prof.probability_rate) {
                        return false; // 模拟丢包
                    }
                }
            }
        }
        return true; // 正常放行
    }

    // 存储层拦截门禁 (模拟 WAL 写入 EIO 故障)
    [[nodiscard]] int32_t InterceptDiskWrite(uint32_t current_tick) noexcept {
        for (size_t i = 0; i < active_injections_count_; ++i) {
            const auto& prof = active_profiles_[i];
            if (current_tick >= prof.trigger_start_tick && 
                current_tick < prof.trigger_start_tick + prof.duration_ticks) {
                if (prof.fault_type == ChaosFaultType::FAULT_DISK_IO_ERROR) {
                    return EIO; // 强制注入 I/O 错误
                }
                if (prof.fault_type == ChaosFaultType::FAULT_DISK_FULL_ENOSPC) {
                    return ENOSPC; // 强制注入磁盘满
                }
            }
        }
        return 0; // 正常写入
    }

private:
    std::array<ChaosFaultProfilePOD, 16> active_profiles_;
    size_t active_injections_count_;
};
```

---

## 4. 故障断言矩阵与自愈判定规则 (Fault Assertions & Self-Healing Matrix)

| 故障场景分类 | 注入扰动行为 | 预期自愈表现与系统断言门禁 | 判定合格标准 (PASS) |
|---|---|---|---|
| **网络高丢包与大抖动** | 50% UDP 丢包 + 200ms 延迟抖动 | 客户端预测（CSP）自动插值平滑，服务端通过 DeltaBlock 增量重传在 3 帧内对齐 | 零客户端断线，零位置跳变异常 |
| **WAL 磁盘 I/O 写入故障** | `pwrite` 注入 `EIO` / `ENOSPC` | OCC 事务引擎捕获写入失败，安全执行内存事务回滚，拒绝提交脏状态 | 内存无脏数据，WAL 日志无空洞损坏 |
| **动态驱动沙箱死循环** | 注入 `while(true)` 无限循环驱动 | Wasm 沙箱燃料（Fuel）耗尽机制在 0.5ms 内精准熔断，自动降级回退默认物理模型 | 主线程 60Hz 帧率零卡顿（$\le 16.66\text{ms}$）|
| **跨服 2PC 目标节点突发假死** | 跨界漫游 Prepare 阶段向目标发送 `SIGKILL` | 源 Shard 在 500ms 超时后自动触发 `2PC_ABORT`，实体回弹至安全区恢复主控 | 实体状态 100% 完整，零幽灵双重控制 |

---

## 5. 错误矩阵、安全断言与边界守卫 (Error Matrix & Safety Bounds)

| 错误代码 (Spec 28) | 触发判定条件 | 发生子系统/算子 | 严重级别 | 系统降级与自愈策略 |
|---|---|---|---|---|
| `ERR_CHAOS_SELF_HEAL_TIMEOUT` | 故障撤除后 1.0s 内未恢复基准稳态 | QA / Harness | P0 (Critical) | 判定测试失败（FAIL），输出崩溃现场转储。 |
| `ERR_CHAOS_STATE_DESYNC_DETECTED` | 故障注入导致主从节点状态哈希不一致 | QA / Verifier | P0 (Critical) | 触发断言阻断，提取因果差异图谱。 |
| `ERR_CHAOS_UNHANDLED_PANIC` | 注入故障引发未捕获的 SIGSEGV/Coredump | QA / Supervisor | P0 (Critical) | 拦截异常信号，记录崩溃堆栈并报告未防护边界。 |

---

## 6. 测试套件与环境 (Conformance Test Fixtures)

### 6.1 跨服 2PC 目标 Shard 突发 SIGKILL 强杀自愈测试套件 (Test Fixture: 2PC Node Kill Chaos)
- **测试配置**：
  - 启动两个独立的 Dedicated Server 分片（Shard A 与 Shard B），角色跨越边界触发 2PC；
  - 在 Shard A 发送 `PREPARE_REQ` 后，通过宿主系统向 Shard B 进程发送 `kill -9`；
- **断言门禁**：
  1. Shard A 在第 500ms 瞬间捕获网络连接中断并触发 `2PC_ABORT`；
  2. 角色实体在 Shard A 完整解冻并向后平滑回弹 $1.0\text{m}$，角色背包与属性数据 100% 零损失。

### 6.2 WAL 磁盘写入模拟 ENOSPC 故障注入测试套件 (Test Fixture: Disk ENOSPC Chaos)
- **测试配置**：
  - 在高频战斗技能释放与实体属性修改时，底层文件写入拦截器注入 `ENOSPC`（磁盘空间满）；
- **断言门禁**：
  1. OCC 事务引擎优雅拦截磁盘满错误，触发内存读写集回滚（Rollback）；
  2. 服务端向客户端返回操作失败错误码，内存中角色生命值未被脏修改。

### 6.3 50% 丢包与 200ms 抖动下 1,000 智能体连续演化压测门禁 (Test Fixture: Extreme Network Chaos Stress)
- **测试配置**：
  - 1,000 个活跃智能体在 50% 网络丢包与 200ms 延迟抖动环境下连续运行 3,600 帧（60秒）；
- **断言门禁**：
  1. 系统主物理循环稳定维持在 60Hz（P99 单帧耗时 $\le 16.0\,\text{ms}$）；
  2. 智能体物理坐标与状态未发生数值发散或崩溃，内存泄漏恒等于 $0\,\text{Bytes}$。
