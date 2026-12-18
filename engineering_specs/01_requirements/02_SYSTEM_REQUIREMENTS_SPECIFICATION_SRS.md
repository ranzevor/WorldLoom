# [WorldLoom-SPEC-REQ-002] 系统需求规格说明书 (System Requirements Specification - SRS)

本文件中的 Linux 专用进程、60Hz、二维网格和量化预算定义参考实时服务器配置。各世界另行选择时间、空间、心智与领域模型，MCP 创作、扩展开发和多模型协作共用[架构](../../docs/design/02-five-layer-architecture.md)及[设计决策](../../docs/design/31-design-decisions.md)中的语义。

> **文档唯一编号**：`WorldLoom-SPEC-REQ-002`
> **文档修订**：`v1.1.0`
> **WorldLoom 设计依据**：`docs/design/00-README.md` 至 `docs/design/32-world-runtime-persistence-contract.md`
> **工程依赖**：`[Ref: WorldLoom-SPEC-REQ-001 §2 AXIOM-001~007]`, `[Ref: WorldLoom-SPEC-REQ-001 §3 FR-K/N/D/S/X/P/M/O]`, `[Ref: WorldLoom-SPEC-REQ-001 §4 NFR-TIME/MEM/CAP/NET/SEC]`

---

## 1. 系统物理上下文与外部实体交互边界 (System Context & External Interfaces)

### 1.1 进程与硬件执行边界 (Physical Process Boundary)
该参考配置采用运行于 Linux (x86_64 / aarch64) 服务器的原生进程，声明四个专有物理线程池及外部接口边界。

```
+---------------------------------------------------------------------------------------------------+
|                        [外部实体: AI Agent / Client / Mod Developer]                             |
+------------------------------------+------------------------------------+-------------------------+
                                     │ (Spec 26 Binary PDU / JSON-RPC)    │ (WASM Bytecode)
                                     ▼                                    ▼
+---------------------------------------------------------------------------------------------------+
|                              WorldLoom 60Hz Dedicated Server 原生执行进程                         |
|                                                                                                   |
|  +------------------------------------+   +----------------------------------------------------+  |
|  |   [Network I/O Worker Pool]        |   |   [WASM Modding Sandbox Worker]                    |  |
|  |   Linux io_uring / epoll 非阻塞     |   |   Wasmtime 燃油配额限制指令解释器                   |  |
|  +-----------------+------------------+   +-----------------+----------------------------------+  |
|                    │ (Lock-Free RingBuffer)                 │ (Buffered PatchSets)                |
|                    ▼                                        ▼                                     |
|  +---------------------------------------------------------------------------------------------+  |
|  |                              [Main Tick 物理调度核心线程]                                   |  |
|  |   Layer-K 代数状态机 ──► Layer-D 碰撞与元胞 ──► Layer-S 视听求交 ──► Layer-N 认知与规划       |  |
|  +-----------------+---------------------------------------------------------------------------+  |
|                    │ (Async Worker Tasks)                                                         |
|                    ▼                                                                              |
|  +------------------------------------+   +----------------------------------------------------+  |
|  |   [Background Async Workers]       |   |   [Direct I/O Persistence Worker]                  |  |
|  |   Raycast BVH 重构 / 宏观 RK4 微分  |   |   WAL 增量差分 Append-Only 日志落盘                |  |
|  +------------------------------------+   +----------------------------------------------------+  |
+---------------------------------------------------------------------------------------------------+
                                     │ (Direct I/O POSIX O_DIRECT)
                                     ▼
+---------------------------------------------------------------------------------------------------+
|                           [物理持久化存储: NVMe SSD / WAL 存储块]                                 |
+---------------------------------------------------------------------------------------------------+
```

### 1.2 物理接口参数与通道配置规范 (Interface Control Parameters)

```cpp
// 严格符合 64 字节 Cache-Line 边界对齐的进程主配置结构体
struct alignas(64) DedicatedServerProcessConfig {
    uint16_t listen_port;                    // 网络监听端口 (默认 7777)
    uint16_t mcp_port;                       // Model Context Protocol JSON-RPC 监听端口 (默认 8080)
    uint32_t max_connected_clients;          // 最大物理客户端连接数 (上限 1024)
    uint32_t max_active_m4_entities;         // M4 活跃物理实体容量上限 (默认 2048)
    uint32_t total_indexed_entities_cap;     // 全量离散实体索引池容量 (默认 131072, 对齐 2^17)
    uint32_t cellular_grid_width;            // 2D 元胞微气候网格宽度 (默认 1024)
    uint32_t cellular_grid_height;           // 2D 元胞微气候网格高度 (默认 1024)
    float    spatial_interest_radius_meters; // 客户端空间兴趣管理广播半径 (默认 50.0f)
    uint32_t wasm_fuel_limit_per_tick;       // 单 Mod 每 Tick WASM 指令燃油配额 (默认 100,000)
    uint8_t  thread_affinity_core_mask;      // CPU 核心亲和性绑核掩码
    uint8_t  enable_simd_avx2_flag;          // SIMD AVX2 向量加速开关 (1: 启用, 0: 回退标量)
    uint8_t  reserved_padding[34];           // 严格填充补齐至 64 字节
};
static_assert(sizeof(DedicatedServerProcessConfig) == 64, "DedicatedServerProcessConfig must be 64 bytes");
```

---

## 2. 运行时执行模式与硬件级约束规范 (Runtime Execution & Hardware Constraints)

### 2.1 60Hz 严格实时 Tick 循环时钟约束 (Real-Time Clock & Jitter Constraints)
- **主循环物理周期**：$\Delta t_{\text{tick}} = 16.6666\dots\text{ms}$（对应基准频率 60.000 Hz）；
- **硬件时钟源**：强制采用 Linux 原生单调纳秒时钟 `CLOCK_MONOTONIC_RAW`，严禁使用受 NTP 步进回拨干扰的系统壁式时钟 `CLOCK_REALTIME`；
- **时钟抖动容差（Clock Jitter Margin）**：单帧调度抖动严格限制在 $\sigma_{\text{jitter}} \le 50.0\,\mu\text{s}$。若单帧执行时间超过 16.666ms，触发欠载与丢帧补救协议（见 §4 降级自愈矩阵）。

```cpp
// 高精度单调时钟帧调度算法伪代码
void RunStrict60HzLoop(DedicatedServerRuntime& runtime) noexcept {
    using clock = std::chrono::steady_clock;
    constexpr auto kFrameInterval = std::chrono::nanoseconds(16666666); // 16.666ms
    auto target_wakeup = clock::now();

    while (runtime.IsRunning()) {
        auto frame_start = clock::now();
        
        // 1. 推进单帧物理与调度管线
        runtime.StepSinglePhysicsFrame(kFrameInterval);
        
        // 2. 计算本帧耗时与休眠补偿
        target_wakeup += kFrameInterval;
        auto now = clock::now();
        if (now < target_wakeup) {
            std::this_thread::sleep_until(target_wakeup);
        } else {
            // 发生单帧超时过载: 执行滑动时钟重置并记录指标
            runtime.RecordFrameBudgetOverrun(now - frame_start);
            target_wakeup = now; // 丢弃累积延迟，防止雪崩式追帧
        }
    }
}
```

### 2.2 内存层次体系与零 GC 停顿规范 (Memory Hierarchy & Zero-GC Guarantees)
- **零动态堆分配原则（Zero Runtime Allocation Policy）**：
  在 60Hz 物理主循环执行期间，**严格禁止任何形式的动态堆内存分配（`malloc` / `new` / `std::vector::push_back` 扩容）**。所有实体数组、组件表、关系图和网络缓冲区必须在系统启动初始化阶段预分配至容量上限；
- **CPU Cache-Line 边界对齐**：所有频繁读取与遍历的组件结构体（Transform, Velocity, Combustion）强制使用 `alignas(64)` 或 16 字节对齐，彻底消除 False Sharing（多核伪共享）；
- **NUMA 架构亲和性**：在多路服务器架构中，主物理调度线程与 Sparse-Set 组件内存池强制绑定至同一 NUMA Node，跨 Node 内存访问惩罚严格限制在 0 次/帧。

### 2.3 浮点数跨平台确定性规范 (Deterministic Floating-Point Standard)
- **IEEE 754 严格对齐**：所有世界代数计算、空间几何与 Runge-Kutta 积分必须使用单精度 32 位（`float`）或双精度 64 位（`double`）标准 IEEE 754 浮点运算；
- **浮点编译配置**：关闭 `-ffast-math` 与 `-fassociative-math`，固定浮点环境和求值次序；在目标平台对相同输入的世界状态逐位比较。

---

## 3. 全量子系统输入/输出契约与状态流转方程 (Subsystem I/O & Transition Contracts)

### 3.1 Layer-K (Kernel) 状态机与 I/O 契约

```
+---------------------------------------------------------------------------------------------------+
|                                 Layer-K 内部状态转移与代数演算                                     |
+---------------------------------------------------------------------------------------------------+
| 输入: Transaction Tx = <ReadSet, WriteSet, Patches, NewFacts>                                     |
| 1. 冲突检测: ∀ k ∈ ReadSet(Tx), LastWriteRev(k) ≤ BaseRev(Tx) ?                                   |
|    ├─ 否: 抛出 ERR_TRANSACTION_CONFLICT_STALE_READ，原子回滚                                       |
|    └─ 是: 进入原子提交阶段                                                                        |
| 2. 状态直和计算: State(e, C) = (ClassRevision(e).Defaults(C) ⊕ TraitDefaults(C)) ⊕ LocalDelta(e, C)|
| 3. M1 宏观常微分步进 (0.1Hz): y_{n+1} = y_n + (Δt/6)(k_1 + 2k_2 + 2k_3 + k_4)                    |
| 输出: Updated WorldRevision R_{new} = R_{old} + 1, StateDeltaStream PDU                           |
+---------------------------------------------------------------------------------------------------+
```

- **数学前置条件**：
  $$\forall p \in \text{Patches}(Tx), \quad \text{IsValid}(\text{TargetHandle}(p)) == \text{true} \quad \land \quad \text{ConstraintCheck}(p) == \text{true}$$
- **数学后置保证**：
  $$\mathcal{R}_{\text{after}} = \mathcal{R}_{\text{before}} + 1 \quad \land \quad \mathcal{M}(X, t_{\text{after}}) \equiv \mathcal{M}(X, t_{\text{before}})$$

---

### 3.2 Layer-D (Driver) 物理环境与寻路契约
- **输入**：`DriverExecutionContext`（包含当前世界坐标切片与元胞高度场）。
- **状态转移演算**：
  1. **元胞微气候顺风燃烧**：
     $$P_{\text{ignite}}(x, y) = \alpha \cdot \text{Temp}(x, y) + \beta \cdot \max(0.0, \vec{v}_{\text{wind}} \cdot \vec{d}_{\text{neighbor}}) - \gamma \cdot \text{Moisture}(x, y)$$
  2. **Minkowski Swept CCD**：
     $$t_{\text{enter}} = \max\left(\frac{B_{\text{exp}}.x_{\min} - P_0.x}{v.x}, \frac{B_{\text{exp}}.y_{\min} - P_0.y}{v.y}\right)$$
- **输出**：`BufferedPatchSet`（位移、速度与燃烧伤害补丁流），提交至 Layer-K OCC 事务队列。

---

### 3.3 Layer-S (Sensory) 空间感知与视听求交契约
- **输入**：观察者坐标与朝向 $\langle P_{\text{obs}}, \theta_{\text{forward}}, \text{FOV} \rangle$，空间障碍物 BVH 树。
- **状态转移演算**：
  1. 视锥多边形角度剔除；
  2. 空间线段射线求交视线阻挡（LOS）；
  3. 声学对数距离衰减：$L = L_0 - 20\log_{10}(\max(1.0, d)) - \Delta_{\text{wall}}$。
- **输出**：`ObservationStream`（带置信度 $c \in [0, 1]$ 的物理事件包），注入 Layer-N。

---

### 3.4 Layer-N (Narrative) 认知演化与 GOAP 规划契约
- **输入**：来自 Layer-S 的 `ObservationStream`，NPC 当前生理动机向量。
- **状态转移演算**：
  1. **贝叶斯信念修正**：若观测到事实 $\phi$，更新信念置信度 $c_{\text{new}}(\phi) = 1.0 - (1.0 - c_{\text{old}})(1.0 - c_o)$；
  2. **情境记忆衰减**：$Score(ep) = Significance \cdot \frac{1}{1 + \lambda \Delta t} \cdot Relevance$；
  3. **GOAP 状态空间 A\* 搜索**：推导满足目标状态的最优行动链序列。
- **输出**：NPC 目标动作意图（Speculative Action）与社交声称事件（Assertion）。

---

### 3.5 Layer-X (External) 空间广播与网络复制契约
- **输入**：Layer-K `StateDeltaStream`，客户端输入包。
- **状态转移演算**：
  1. 空间 QuadTree 距离裁剪（$R \le 50\text{m}$）；
  2. 客户端预测状态与服务端权威快照校验，偏差超标触发 CSP 回滚重放。
- **输出**：Spec 26 二进制协议数据单元（20 字节定长帧头 + DeltaBlock Payload）。

---

## 4. 全量故障注入、异常模式与降级自愈矩阵 (Failure Modes & Self-Healing Matrix)

| 故障编号 | 故障场景与异常现象 | 触发检测条件 | 关联错误码 (Spec 28) | 系统降级与自愈策略 |
|---|---|---|---|---|
| **FLT-001** | OCC 事务读写并发冲突 | `read_set` 与并发写入重叠 | `ERR_TRANSACTION_CONFLICT_STALE_READ` | 立即丢弃当前事务，拉取最新 `WorldRevision` 重新推演并重试（最多重试 3 次，超时则丢弃）。 |
| **FLT-002** | 迟到事务因果断裂 | 操作目标实体在历史中已消亡 | `ERR_CAUSAL_DEPENDENCY_INVALIDATED` | 彻底拒绝提交，向源调用方抛出因果失效错误，触发 Layer-N 叙事动作补偿。 |
| **FLT-003** | 类继承多重菱形冲突 | C3 线性化候选头全在 Tail 中 | `ERR_CLASS_INCONSISTENT_HIERARCHY` | 阻断该 `ClassRevision` 动态注册，强制回退至最近稳定基类版本。 |
| **FLT-004** | 子类字段约束非法放大 | 重写字段超出父类交集约束 | `ERR_CONSTRAINT_VIOLATION` | 注册期静态类型守卫拦截，拒绝非法类定义入库。 |
| **FLT-005** | 启用质量守恒的模型在表示转换中超出声明误差 | 扣除边界通量与源汇后，候选转移违反模型契约 | `ERR_MASS_CONSERVATION_VIOLATION` | 拒绝转换并保留原表示，记录量、单位、来源及差额。模型定义允许补偿时，以有来源的独立候选重新检查和采用。 |
| **FLT-006** | 协议数据包 CRC32 校验失败 | 接收端 CRC32 与包头不符 | `ERR_CHECKSUM_FAILED` | 立即丢弃该损坏数据包，向发送端请求该 `sequence_id` 的增量重传。 |
| **FLT-007** | 协议版本握手不兼容 | 客户端 Version $\neq$ 服务端 Version | `ERR_PROTOCOL_VERSION_MISMATCH` | 发送握手拒绝 PDU，并在 100ms 后强制切断网络 TCP 连接。 |
| **FLT-008** | 参考实时配置的单帧计算预算超标 | 单 Tick 执行时间 $> 16.666\text{ms}$ | `WARN_FRAME_OVERRUN` | 记录超时并减少纯表现工作。模型分辨率或任务节奏调整先核对误差、依赖与保留契约，关键到期工作继续结算。无法完成本次关键结算时保留最后有效世界边界并返回具体状态。 |
| **FLT-009** | 实体句柄 Use-After-Free 访问 | `handle.gen != generations[idx]` | `ERR_HANDLE_INVALID` | 内存保护拦截，返回 `std::nullopt` 安全空值，防止非法内存指针读写崩溃。 |
| **FLT-010** | WASM Mod 插件死循环挂起 | WASM 指令计数超过燃油配额 | `ERR_WASM_OUT_OF_FUEL` | 触发 WASM 虚拟机硬性陷阱中断（Trap），强行终止该 Mod 本帧执行并隔离沙箱。 |
| **FLT-011** | 空间线段 BVH 树退化 | BVH 树深度超过 32 层 | `WARN_BVH_DEGENERATION` | 标记重构脏位，交由后台异步 Worker 线程在 200ms 内完成全量空间 SAH 重建。 |
| **FLT-012** | 2PC 跨服漫游目标节点超时 | 目标分片 500ms 内未返回 ACK | `ERR_SHARD_HANDOFF_TIMEOUT` | 执行 `ABORT_HANDOFF` 回滚事务，在源节点解除实体锁定并恢复权威控制。 |
| **FLT-013** | 客户端预测状态严重漂移 | 客户端状态与服务端误差 $> 1.0\text{m}$ | `ERR_CSP_DESYNC` | 下发该接收者获准读取的权威基线，客户端清空相应预测缓冲并对齐。 |
| **FLT-014** | 审计哈希链断裂篡改 | $H_k \neq \text{SHA256}(\dots \parallel H_{k-1})$ | `ERR_AUDIT_INTEGRITY_COMPROMISED` | 触发最高级安全警报，锁定可疑角色权限并生成不可篡改取证日志。 |
| **FLT-015** | 参考配置的常驻内存逼近阈值 | 常驻内存超过 230MB (配额 90%) | `WARN_MEMORY_PRESSURE` | 回收可重建缓存，对符合保留契约的对象形成摘要候选。转换受身份、义务和查询要求约束，预算仍不足时拒绝新增工作或返回等待与恢复动作。 |
| **FLT-016** | 模型输出包含 NaN / Inf | 候选数值违反字段模式 | `ERR_FLOATING_POINT_ANOMALY` | 拒绝该候选并保留最后有效状态，定位模型、字段、输入修订与原因。已发布数据损坏进入明确恢复流程。 |

---

## 5. 测试夹具与环境 (Conformance Fixtures)

### 5.1 真实二进制 PDU 协议帧十六进制测试夹具 (Test Fixture: Spec 26 Raw Bytes)
- **原始测试包（20 字节规范帧头 + 16 字节 Payload）**：
  ```
  00000000: 47 57 45 31 00 01 00 10 00 00 03 e9 00 00 00 10  WLM1............
  00000010: 8c 4f e3 b2 00 00 00 01 00 00 00 02 41 54 54 41  .O..........ATTA
  00000020: 43 4b 00 19                                      CK..
  ```
  - `0x00..0x03`: `0x574C4D31` ('WLM1' Magic)
  - `0x04..0x05`: `0x0001` (Version 1)
  - `0x06..0x07`: `0x0010` (PduType: PDU_TRANSACTION_SUBMIT)
  - `0x08..0x0B`: `0x000003E9` (SeqId: 1001)
  - `0x0C..0x0F`: `0x00000010` (Payload Length: 16 Bytes)
  - `0x10..0x13`: `0x8C4FE3B2` (IEEE 802.3 CRC32 Checksum)
  - `0x14..0x23`: 16 字节二进制有效载荷。
- **断言要求**：
  1. 正常传入时反序列化必须返回 `ErrorCode::SUCCESS` 且字段无损；
  2. 将 `0x10` 处的 CRC32 或 Payload 任意比特翻转，反序列化必须返回 `ErrorCode::ERR_CHECKSUM_FAILED`。

### 5.2 真实 100,000 实体高通量并发物理压测夹具 (Test Fixture: 100k Entities)
- **硬件环境**：单节点 Linux x86_64, 8 核心 CPU, 16GB 内存；
- **测试配置**：在 Sparse-Set ECS 中真实实例化 100,000 个带 `Transform` 与 `Combustion` 组件的实体，其中 2,000 个在视口内执行 60Hz 连续移动与 CCD 碰撞求交；
- **断言门禁**：
  1. 单 Tick 执行耗时 10,000 帧统计中 P99 延迟严格 $< 12.0\text{ms}$，最大单帧延迟 $\le 16.666\text{ms}$；
  2. 真实物理内存占用稳定在 $\le 180\text{MB}$（远低于 256MB 硬上限），AddressSanitizer 检出内存泄漏恒等于 0 字节。
