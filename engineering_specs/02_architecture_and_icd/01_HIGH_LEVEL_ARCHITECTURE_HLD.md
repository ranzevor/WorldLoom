# [WorldLoom-SPEC-ARCH-001] 系统总体架构设计说明书 (High-Level Architecture & Concurrency Model - HLD)

> **文档唯一编号**：`WorldLoom-SPEC-ARCH-001`  
> **文档修订**：`v1.1.0`  
> **WorldLoom 设计依据**：`docs/design/02-five-layer-architecture.md`, `docs/design/01-vision-and-principles.md`, `docs/design/06-runtime-scheduler.md`, `docs/design/14-server-and-network.md`  
> **工程依赖**：`[Ref: WorldLoom-SPEC-REQ-001 §2 AXIOM-001~007]`, `[Ref: WorldLoom-SPEC-REQ-002 §1~§3]`, `[Ref: WorldLoom-SPEC-REQ-008 §1~§3]`  

---

## 1. 五层职责、接口与执行阶段 (Layer Responsibilities and Execution Phases)

本规约的固定线程池、二维空间、60Hz 和内存布局适用于参考实时服务器配置。MCP 作者流程和扩展开发通过相应任务宿主连接世界服务，领域模型、生成任务与内容采用遵循[架构](../../docs/design/02-five-layer-architecture.md)、[模型](../../docs/design/07-driver-algorithm-framework.md)和[生成契约](../../docs/design/08-narrative-llm-system.md)。

### 1.1 五层模块与接口 (Layer Modules and Interfaces)
WorldLoom 的现有参考实现通过 Layer-K、Layer-D、Layer-S、Layer-N 和 Layer-X 协作完成状态采用、模型计算、观察、决策与输入输出。模块按 AXIOM-007 交换只读视图、行动意图、候选效果和结果，权威状态由对应运行所有者采用。源码依赖由 CMake 模块目标定义，下图列出该参考实现的构件与交接接口。

```
+---------------------------------------------------------------------------------------------------+
|                        [外部实体: 客户端网络 / AI Agent / Mod 插件 / 存储介质]                    |
+------------------------------------+------------------------------------+-------------------------+
                                     │ (Spec 26 Binary PDU / MCP JSON-RPC)│ (Direct I/O O_DIRECT)
                                     ▼                                    ▼
+---------------------------------------------------------------------------------------------------+
| [Layer-X: 外部服务层 (External)]                                                                  |
| - Dedicated Server 60Hz 权威循环  - QuadTree 空间兴趣管理 (AOI)  - 客户端预测回滚 (CSP)            |
| - 2PC 分布式跨服漫游状态机         - Model Context Protocol (MCP) JSON-RPC 2.0 服务端端点          |
+------------------------------------+--------------------------------------------------------------+
                                     │ (只读视图只读切片 std::span<const uint8_t> 向上暴露)
                                     ▼ (原子补丁包 BufferedPatchSet 向下提交)
+---------------------------------------------------------------------------------------------------+
| [Layer-N: 叙事与智能层 (Narrative)]                                                               |
| - 模态认知图谱 (Epistemic Graph)   - 指数衰减情境记忆库 (Episodic Store) - 生理动机稳态 FSM       |
| - 逆向 A* GOAP 动作空间规划器      - 最小充分叙事树 (MSNT)            - Token 预算上下文编译器    |
+------------------------------------+--------------------------------------------------------------+
                                     ▲
                                     │ (ObservationEventPDU 多模态观测包单向注入)
+------------------------------------+--------------------------------------------------------------+
| [Layer-S: 空间感知层 (Sensory)]                                                                   |
| - 极坐标视锥多边形空间裁剪         - 空间线段 BVH 树加速视线遮挡 (LOS) - 声学平方反比与对数衰减   |
| - 视听多模态 Noisy-OR 证据融合算子 - 64B Cache 对齐 Observation PDU 序列化封装                     |
+------------------------------------+--------------------------------------------------------------+
                                     ▲
                                     │ (物理实体空间坐标与元胞场只读切片)
+------------------------------------+--------------------------------------------------------------+
| [Layer-D: 驱动与环境层 (Driver)]                                                                  |
| - DriverABI 纯虚沙箱接口           - ServiceCapability 动态无锁热插拔  - 1024×1024 双缓冲元胞场   |
| - 顺风野火偏微分扩散求解器         - Minkowski Swept CCD 连续碰撞检测   - NavMesh Funnel 动态寻路  |
+------------------------------------+--------------------------------------------------------------+
                                     ▲
                                     │ (底层实体组件密集数组与权威时间 Tick)
+------------------------------------+--------------------------------------------------------------+
| [Layer-K: 内核代数层 (Kernel)]                                                                    |
| - 有限世界代数七元组状态空间       - 64位世代代数句柄分配器 (Generational Index Handle)            |
| - 64B Cache 对齐 Sparse-Set ECS     - 双向 CSR 拓扑关系超图             - 不可变 ClassRevision 注册|
| - C3 超类线性化 MRO 拓扑解析       - 三层状态直和推导算子 (Direct-Sum) - 乐观并发事务引擎 (OCC)   |
| - M1 宏观常微分方程组 (RK4 0.1Hz)  - 双向具象化守恒算子 (Refine/Abstract) - WAL 增量差分持久化    |
+---------------------------------------------------------------------------------------------------+
```

### 1.2 所有权、采用与阶段依赖 (Ownership, Adoption and Stage Dependencies)
1. **单向只读视图暴露（Downward Read-Only Projections）**：
   上层模块访问底层模块数据时，仅能获取 `std::span<const uint8_t>` 或经过值拷贝的不可变结构体（`const T&`），严禁跨层持有指向内部数据结构的可变指针或引用；
2. **单向原子事务提交（Upward Atomic Mutation）**：
   上层模块对世界状态的修改，强制封装为包含前置条件位掩码与差分键值对的 `BufferedPatchSet`，通过 Layer-K OCC 事务队列统一排序与原子提交，严禁绕过内核直接修改物理内存；
3. **阶段依赖与跨周期反馈**：
   单次结算的阶段依赖图由 Kahn 算法排序；依赖成环时拒绝该调度配置。已采用状态经 S 形成观察，N 据此提出下一行动，X 交付结果并接收后续输入；这些反馈以事件和行动连接到下一结算。D 在候选状态上的即时反应由规则的轮次、事件数量和终止政策约束。
4. **传输与进程内调用**：
   进程内使用类型化请求、只读视图和候选结果；Spec 26 传输边界按 ICD-001 与 ICD-002 编解码。发布记录保留世界、分支、规则版本和行动关联。

```mermaid
flowchart LR
    I[玩家与作者输入] --> X[宿主适配]
    X --> K[内核裁定与采用]
    K --> D[领域候选计算]
    D --> K
    K --> S[按通道观察]
    S --> N[心智与叙事]
    N --> A[后续行动意图]
    A --> K
    K --> R[保存与结果交付]
```

---

## 2. 全系统数据流图 (Data Flow Diagrams - DFD)

### 2.1 DFD Level 0: 顶层上下文数据流图 (System Context DFD)

```
                       [ 客户端集群 (TCP/UDP) ]
                               │        ▲
               Spec 26 Request │        │ Spec 26 DeltaBlock Broadcast
                               ▼        │
                  +──────────────────────────────+
                  │                              │
[ 创作者/Agent ] ──►│   WorldLoom 60Hz 独立服务端进程   │──► [ NVMe 存储介质 ]
 (MCP JSON-RPC)   │  (Dedicated Server Process)  │   (WAL Direct I/O O_DIRECT)
                  │                              │
                  +──────────────────────────────+
                               ▲        │
               WASM Bytecode   │        │ Diagnostic Telemetry
                               │        ▼
                       [ WASM Mod 开发者 / 可观测性监控 ]
```

### 2.2 DFD Level 1: 五层子系统间数据流转全景图 (Subsystem Inter-flow DFD)

```
[网络 I/O 队列] ──► (Process 1.0: Layer-X 解包校验) ──► ClientInputPackets ──┐
                                                                              │
┌─────────────────────────────────────────────────────────────────────────────┘
▼
(Process 2.0: Layer-K OCC 事务仲裁) ◄── [BufferedPatchSet 来自各层]
   │
   ├─► 更新 [Sparse-Set ECS 状态池] ──► 权威物理快照 ──► (Process 3.0: Layer-D 物理与元胞模拟)
   │                                                             │
   │                                                             ├─► 实体碰撞位移与燃烧伤害补丁
   │                                                             │
   │                                                             ▼
   │                                                    (Process 4.0: Layer-S 视听求交)
   │                                                             │
   │                                                             ├─► ObservationEventPDU 观测流
   │                                                             │
   │                                                             ▼
   │                                                    (Process 5.0: Layer-N 认知与 GOAP)
   │                                                             │
   │                                                             └─► Speculative Actions 意图补丁
   ▼
(Process 6.0: Layer-X 空间兴趣广播) ◄── [DeltaBlock 状态增量]
   │
   └─► 序列化为 20B 帧头 Spec 26 PDU ──► [网络发送队列] ──► 广播至各个客户端
```

---

## 3. 并发执行模型与多物理线程池调度拓扑 (Concurrency Model & Multi-Threading Topology)

### 3.1 五大专有物理线程池职责与拓扑 (Five Dedicated Thread Pools)

```
+---------------------------------------------------------------------------------------------------+
|                        WorldLoom 独立服务端 5 大物理线程池与无锁管道通信拓扑                      |
+---------------------------------------------------------------------------------------------------+
| 1. [Main Tick 物理主线程] (CPU Core 0 绑定, 60Hz 严格单调时钟驱动)                                 |
|    - 唯一写入者 (Single Writer): 串行执行 Layer-K OCC 提交、Layer-D、Layer-S、Layer-N、Layer-X     |
|                                                                                                   |
|    ▲ (MPSC Lock-Free RingBuffer)           ▲ (Double-Buffer Swap)         │ (SPSC RingBuffer)     |
|    │                                       │                              ▼                       |
| 2. [Network I/O Workers] (2 线程)    3. [WASM Mod Workers] (2 线程) 4. [Direct I/O Worker] (1 线程)|
|    - io_uring/epoll 非阻塞网络收发         - Wasmtime 燃油沙箱独立运行    - POSIX O_DIRECT WAL 落盘 |
|                                                                                                   |
|    │ (Async Task Submission)                                                                      |
|    ▼                                                                                              |
| 5. [Background Async Workers] (2 线程)                                                            |
|    - 空间 BVH 树 SAH 异步重构、0.1Hz M1 宏观常微分方程 RK4 数值积分求解                           |
+---------------------------------------------------------------------------------------------------+
```

### 3.2 跨线程无锁单向环形队列定义 (Lock-Free SPSC/MPSC RingBuffer)

```cpp
template <typename T, uint32_t kCapacity = 4096>
class alignas(64) LockFreeSPSCQueue {
public:
    static_assert((kCapacity & (kCapacity - 1)) == 0, "Capacity must be power of 2");
    static_assert(alignof(T) <= 64, "Element alignment must fit within cache line");

    LockFreeSPSCQueue() : head_(0), tail_(0) {}

    bool Push(const T& item) noexcept {
        const uint32_t current_tail = tail_.load(std::memory_order_relaxed);
        const uint32_t current_head = head_.load(std::memory_order_acquire);

        if ((current_tail - current_head) >= kCapacity) {
            return false; // 队列已满
        }

        buffer_[current_tail & kMask] = item;
        tail_.store(current_tail + 1, std::memory_order_release);
        return true;
    }

    bool Pop(T& item) noexcept {
        const uint32_t current_head = head_.load(std::memory_order_relaxed);
        const uint32_t current_tail = tail_.load(std::memory_order_acquire);

        if (current_head == current_tail) {
            return false; // 队列为空
        }

        item = buffer_[current_head & kMask];
        head_.store(current_head + 1, std::memory_order_release);
        return true;
    }

private:
    static constexpr uint32_t kMask = kCapacity - 1;
    alignas(64) std::atomic<uint32_t> head_;
    alignas(64) std::atomic<uint32_t> tail_;
    std::array<T, kCapacity> buffer_;
};
```

---

## 4. Kahn 算法驱动的子系统依赖 DAG 拓扑排序 (Kahn DAG Subsystem Scheduler)

### 4.1 子系统依赖有向无环图定义 (Subsystem Dependency DAG)
在 Dedicated Server 的 60Hz 配置中，每个物理 Tick 内部，Layer-D 与 Layer-K 的子系统演化严格遵循 Kahn 拓扑排序算法确定的偏序顺序执行：

```
                 [ 01: Weather (天气微气候场) ]
                               │
                               ▼
                [ 02: Hydrology (水文重力扩散) ]
                               │
                               ▼
                [ 03: Wildfire (元胞野火顺风燃烧) ]
                               │
            ┌──────────────────┴──────────────────┐
            ▼                                     ▼
[ 04: Dynamic NavMesh A* 阻断更新 ]    [ 05: Minkowski CCD 连续碰撞 ]
            │                                     │
            └──────────────────┬──────────────────┘
                               ▼
                  [ 06: Boids 群聚运动协同 ]
                               │
                               ▼
                  [ 07: Transform 最终位置更新 ]
```

### 4.2 Kahn 拓扑排序算法实现 (Kahn Topological Sort Algorithm)

```cpp
struct SystemNode {
    uint32_t system_id;
    uint32_t in_degree;
    std::vector<uint32_t> dependents;
    std::function<void(const DriverExecutionContext&)> execute_func;
};

// 编译期/启动期执行的 Kahn 拓扑排序算法
std::vector<uint32_t> BuildDeterministicExecutionSchedule(std::span<SystemNode> systems) noexcept {
    std::vector<uint32_t> execution_order;
    execution_order.reserve(systems.size());

    std::vector<uint32_t> in_degrees(systems.size());
    std::queue<uint32_t> zero_in_degree_queue;

    for (size_t i = 0; i < systems.size(); ++i) {
        in_degrees[i] = systems[i].in_degree;
        if (in_degrees[i] == 0) {
            zero_in_degree_queue.push(i);
        }
    }

    while (!zero_in_degree_queue.empty()) {
        uint32_t u = zero_in_degree_queue.front();
        zero_in_degree_queue.pop();
        execution_order.push_back(u);

        for (uint32_t v : systems[u].dependents) {
            if (--in_degrees[v] == 0) {
                zero_in_degree_queue.push(v);
            }
        }
    }

    // 若排序结果长度小于系统总数，说明存在环形依赖死锁
    if (execution_order.size() != systems.size()) {
        // 触发静态断言阻断启动并抛出错误
        std::terminate();
    }

    return execution_order;
}
```

---

## 5. 全系统接口契约总览与路由矩阵 (System Interface Contracts Matrix)

| 跨层通信管道 | 通信媒介/协议 | 数据结构规格 | 时间复杂度 | 内存隔离与同步机制 |
|---|---|---|---|---|
| **Layer-K $\to$ Layer-D** | 内部内存映射 | 只读切片 `std::span<const uint8_t>` | $\mathcal{O}(1)$ | 零内存拷贝，只读视图指针传递。 |
| **Layer-D $\to$ Layer-K** | OCC 事务补丁 | 连续结构 `BufferedPatchSet` | $\mathcal{O}(N)$ | 线程独占输出缓冲区，帧末原子提交。 |
| **Layer-D $\to$ Layer-S** | 空间坐标同步 | 紧凑数组 `TransformPOD[131072]` | $\mathcal{O}(1)$ | 64B Cache 对齐密集数组顺序扫描。 |
| **Layer-S $\to$ Layer-N** | 感知观测注入 | 二进制包 `ObservationEventPDU` | $\mathcal{O}(1)$ | 64B 对齐无锁 SPSC 环形队列单向传递。 |
| **Layer-N $\to$ Layer-K** | 动作意图提交 | 动作指令 `SpeculativeAction` | $\mathcal{O}(1)$ | OCC 乐观读写集坐标比对与原子回滚。 |
| **Layer-K $\to$ Layer-X** | 状态增量同步 | 增量数据块 `DeltaBlock` | $\mathcal{O}(M)$ | 脏位掩码过滤，仅广播发生变更字段。 |
| **Layer-X $\to$ Client**  | 网络套接字 | Spec 26 定长 20B 帧头二进制 PDU | $\mathcal{O}(1)$ | io_uring 异步非阻塞发送，$\le 128\text{KB/s}$。 |
| **Agent $\to$ Layer-X** | stdio / Streamable HTTP | MCP 工具、版本元数据及类型化业务参数 | 按解析与任务预算有界 | 按作者、开发者、模型提供者、审核者及角色授权，完整工作流见[MCP 契约](../../docs/design/13-mcp-and-external-agent.md)。 |

---

## 6. 架构测试用例与环境 (Conformance Fixtures)

### 6.1 跨层内存指针隔离与无侧信道静态断言夹具 (Test Fixture: Zero-Side-Channel Guard)
- **测试方法**：
  1. 通过 Clang AST 语法树遍历与 AddressSanitizer 内存越界检测；
  2. 验证 Layer-D、Layer-S、Layer-N 的实现类头文件中绝对未包含 Layer-K 内部可变数据结构指针；
- **断言门禁**：
  - 跨层裸指针引用数量恒等于 $0$；
  - 跨层数据访问仅通过只读切片与原子 `PatchSet`。

### 6.2 5 大物理线程池并发无死锁与数据流压测 (Test Fixture: ThreadSanitizer Concurrency Stress)
- **测试配置**：
  - 启动 5 大线程池，在高并发网络收发（1,024 连接）、WASM 沙箱执行、BVH 重建及 WAL 落盘全负荷下连续运行 10,000 帧；
- **断言门禁**：
  1. ThreadSanitizer（TSan）检测数据竞态（Data Race）数量恒等于 $0$；
  2. 10,000 帧内无任何死锁（Deadlock）挂起或环形队列溢出崩溃。

### 6.3 Kahn DAG 拓扑排序确定性时序夹具 (Test Fixture: Kahn DAG Determinism)
- **测试配置**：
  - 对 16 个子系统节点进行随机依赖扰动并执行拓扑排序；
- **断言门禁**：
  - 排序输出序列严格满足本次结算的阶段先后约束；
  - 注入阶段环形依赖时，算法在 $0.1\text{ms}$ 内精准拦截并终止非法配置；跨周期观察与后续行动反馈正常接纳。
