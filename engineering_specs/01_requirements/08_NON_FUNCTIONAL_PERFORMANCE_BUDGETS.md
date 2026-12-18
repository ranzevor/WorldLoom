# [WorldLoom-SPEC-REQ-008] 全系统硬件级非功能性能预算与物理内存布局规格说明书 (Non-Functional Performance Budgets & Physical Memory Layout - Specification)

> **文档唯一编号**：`WorldLoom-SPEC-REQ-008`  
> **文档修订**：`v1.1.0`  
> **WorldLoom 设计依据**：`docs/design/16-observability-benchmark-security.md`, `docs/design/06-runtime-scheduler.md`, `docs/design/00-README.md`, `docs/design/02-five-layer-architecture.md`  
> **工程依赖**：`[Ref: WorldLoom-SPEC-REQ-001 §4 NFR-TIME/MEM/CAP/NET/SEC]`, `[Ref: WorldLoom-SPEC-REQ-002 §2]`, `[Ref: WorldLoom-SPEC-REQ-003~REQ-007]`  

---

## 1. 60Hz 严格实时帧时间预算微秒级分配表 (Microsecond Frame Time Budget Allocation)

本文量化指标对应下述 60Hz 运行配置及其硬件、负载和模块组合，作为该配置的验收要求。其他时间、领域与模型组合声明各自预算。外部模型、创作、扩展开发和生成审核分别计算资源与等待预算，世界采用时继续执行共同语义契约。

### 1.1 60Hz 单物理帧流水线执行预算全景表 (16.666ms Frame Budget Table)
在 WorldLoom 权威服务端中，单物理帧基准周期严格锁定为 $\Delta t_{\text{tick}} = 16.6666\dots\text{ms}$（$16,666.6\,\mu\text{s}$）。各子系统流水线执行时间严格执行硬性配额预算：

```
+---------------------------------------------------------------------------------------------------+
|               WorldLoom 60Hz 权威服务端单物理帧流水线微秒级预算表 (16,666.6 μs Total Budget)      |
+--------------------------------------------------------------------+--------------+---------------+
| 执行阶段与子系统模块                                               | 时间预算(μs) | 占帧比例(%)   |
+--------------------------------------------------------------------+--------------+---------------+
| Phase 1: 网络 I/O 轮询收包与 Spec 26 二进制反序列化 (io_uring)      |     400.0 μs |        2.40 % |
| Phase 2: Layer-K OCC 读写冲突比对、三层状态直和推导与版本推进      |   2,500.0 μs |       15.00 % |
| Phase 3: Layer-D 动态运动、Minkowski CCD 碰撞求交与 NavMesh 寻路   |   5,500.0 μs |       33.00 % |
| Phase 4: Layer-D 2D 双缓冲元胞微气候、水文流动与野火差分模拟       |   2,000.0 μs |       12.00 % |
| Phase 5: Layer-S 视锥空间多边形裁剪、BVH 视线遮挡与声学衰减计算    |   3,000.0 μs |       18.00 % |
| Phase 6: Layer-N 认知信念图谱演化、情境记忆检索与 GOAP 动作规划    |   2,000.0 μs |       12.00 % |
| Phase 7: Layer-X QuadTree 空间兴趣裁剪与 DeltaBlock 广播封包发送   |   1,000.0 μs |        6.00 % |
| Margin:  Linux 系统调用、内核上下文切换与硬件中断安全冗余余量      |     266.6 μs |        1.60 % |
+--------------------------------------------------------------------+--------------+---------------+
| 全系统物理帧总耗时硬性门禁上限 (Frame Hard Deadline)               |  16,666.6 μs |      100.00 % |
+--------------------------------------------------------------------+--------------+---------------+
```

### 1.2 多频分频调度矩阵 (Multi-Rate Execution Matrix)
该参考配置以单服务器承载 100,000 级离散实体为目标，按模型契约选择以下调度频率。具体步长需满足保留查询、误差和到期义务，空间可见性参与优先级计算。

| 调度频级 | 对应执行频率 | 步进周期 ($\Delta t$) | 承载语义状态与计算内容 | 单次执行耗时预算 |
|---|---|---|---|---|
| **High Frequency (M4/M5)** | **60.0 Hz** | $16.666\text{ms}$ | 视口内 2,000 个活跃物理实体、CCD 连续碰撞、高精度视听与动画 | $\le 15.0\text{ms}$ |
| **Medium Frequency (M3)** | **10.0 Hz** | $100.0\text{ms}$ (每 6 Ticks) | 远端阵营大军宏观移动、粗粒度拓扑骨架连接更新 | $\le 4.0\text{ms}$ |
| **Low Frequency (M1/M2)** | **0.1 Hz** | $10.0\text{s}$ (每 600 Ticks) | 全局宏观连续偏微分方程组求解（人口增长、宏观生态差分、水文循环） | $\le 2.0\text{ms}$ |

---

## 2. 256MB 单节点总常驻物理内存布局全景拓扑 (256MB Static Memory Topology)

### 2.1 零动态堆分配物理内存分块规划 (Zero-GC Preallocated Memory Map)
WorldLoom 内核在系统初始化阶段一次性预分配 $256.0\text{MB}$ 连续物理内存（通过 Linux `mmap(MAP_ANONYMOUS | MAP_POPULATE)` 锁定），严禁运行期 `malloc`/`new` 扩容：

```
+---------------------------------------------------------------------------------------------------+
|                        WorldLoom 单服务器节点 256.0 MB 静态物理内存空间布局全景图                 |
+--------------------------------------------------------------------+--------------+---------------+
| 物理内存分块 (Memory Segment)                                      | 预分配容量   | 内存结构特征  |
+--------------------------------------------------------------------+--------------+---------------+
| Block 0: 全局实体句柄代际索引池 (131,072 Slots × 8 Bytes)          |      1.0 MB  | 紧凑数组连续  |
| Block 1: Layer-K Sparse-Set ECS 组件密集内存池 (Transform, Velocity)|     64.0 MB  | 64B Cache对齐 |
| Block 2: Layer-K 双向 CSR 拓扑关系超图存储池 (In/Out Edges)        |     16.0 MB  | 紧凑压缩行    |
| Block 3: Layer-D 1024×1024 双缓冲元胞微气候物理场 (2 × 16MB)       |     32.0 MB  | 乒乓连续网格  |
| Block 4: Layer-S 空间线段 BVH 树与几何多边形拓扑池                 |     16.0 MB  | SAH 线性扁平  |
| Block 5: Layer-N 智能体模态认知图谱与 128 槽位情境记忆池           |     48.0 MB  | 定长循环内存池|
| Block 6: Layer-X 1024 物理客户端网络环形缓冲区与 QuadTree 索引     |     32.0 MB  | 无锁环形队列  |
| Block 7: WAL 增量差分日志直接 I/O 写入缓冲区 (Direct I/O O_DIRECT) |     16.0 MB  | 4KB 扇区对齐  |
| Block 8: WASM Mod 沙箱虚拟机指令栈、系统元数据与可观测性遥测直方图 |     31.0 MB  | 隔离内存沙箱  |
+--------------------------------------------------------------------+--------------+---------------+
| 全系统物理内存总常驻硬性上限 (Static Memory Cap)                   |    256.0 MB  | 零运行时扩容  |
+--------------------------------------------------------------------+--------------+---------------+
```

### 2.2 实体级内存开销配额指标 (Per-Entity Memory Quotas)
- **全局离散实体元数据索引配额**：$\le \mathbf{64\,\text{Bytes}}$ / 实体；
- **M4 活跃物理实体全量组件配额**：$\le \mathbf{512\,\text{Bytes}}$ / 实体；
- **单智能体认知记忆配额**：$\le \mathbf{8.0\,\text{KB}}$ / 智能体（包含 64 个信念节点与 128 个情境记忆切片）。

---

## 3. 硬件级 Cache-Line 对齐与 NUMA 内存亲和性规约 (Cache-Line & NUMA Constraints)

### 3.1 64 字节 Cache-Line 对齐要求 (Cache-Line Alignment Rule)
为了彻底消除多核并发执行中的 **伪共享（False Sharing）**，所有频繁高频遍历的结构体必须严格满足 `alignas(64)`：

```cpp
// 64 字节 Cache-Line 边界静态断言模板
template <typename T>
constexpr void EnforceCacheLineAlignment() noexcept {
    static_assert(alignof(T) == 64, "Type must align to 64-byte boundary");
    static_assert(sizeof(T) % 64 == 0, "Type size must be an exact multiple of 64 bytes");
}
```

### 3.2 NUMA 架构绑核与内存亲和性 (NUMA Pinning Standard)
- **调度核绑定（Core Pinning）**：物理服务端进程主调度线程通过 `pthread_setaffinity_np` 绑定至固定的物理 CPU Core 0；
- **本地内存分配（Local NUMA Allocation）**：Layer-K、Layer-D 内存池通过 Linux `numa_alloc_onnode` 强制分配至 Core 0 所属的本地 NUMA Node 0，**跨 NUMA Node 远程内存访问惩罚严格限制为 0 次/帧**。

---

## 4. 网络下行带宽与协议打包开销预算 (Network Bandwidth & Protocol Overhead Budgets)

| 需求指标编号 | 性能预算维度 | 严格量化指标阈值 | 测量环境与测试方法 |
|---|---|---|---|
| **NFR-NET-01** | 单客户端 60Hz 差分同步带宽 | **平均 $\le 64.0\,\text{KB/s}$**，峰值（大量实体涌入）严格 $\le \mathbf{128.0\,\text{KB/s}}$。 | 真实物理网络套接字流量嗅探统计。 |
| **NFR-NET-02** | 协议头部额外开销比率 | 20 字节 Spec 26 定长 Packed 帧头占总下行网络传输比例 **$\le \mathbf{5.0\%}$**。 | 真实二进制 PDU 吞吐与 Payload 比率分析。 |
| **NFR-NET-03** | 1024 客户端并发总吞吐 | 单节点全量 1024 物理客户端并发广播总带宽 **$\le \mathbf{65.0\,\text{MB/s}}$**（约 $520\text{Mbps}$）。 | 真实万兆网卡并发网络压测。 |
| **NFR-SEC-01** | 协议单比特变异篡改拦截率 | IEEE 802.3 CRC32 校验域对数据包单比特/多比特变异拦截率达到严格的 **$\mathbf{100.0\%}$**。 | 100 万次变异模糊测试 (Mutation Fuzzing)。 |
| **NFR-GC-01** | 垃圾回收停顿时间 | 采用 C++20 原生预分配内存体系，**GC 停顿时间恒等于 $0.0\,\text{ms}$**。 | 纳秒级硬件调度抖动直方图统计。 |

---

## 5. 全量可观测性性能度量、告警水位线与自愈熔断机制 (Telemetry & Circuit Breakers)

### 5.1 纳秒级延迟直方图无锁采样结构 (Lock-Free Telemetry Histograms)

```cpp
struct alignas(64) FrameLatencyHistogram {
    std::atomic<uint64_t> bucket_under_8ms{0};   // < 8.0ms
    std::atomic<uint64_t> bucket_8_to_12ms{0};   // 8.0ms ~ 12.0ms (P99 正常区间)
    std::atomic<uint64_t> bucket_12_to_15ms{0};  // 12.0ms ~ 15.0ms (预警区间)
    std::atomic<uint64_t> bucket_15_to_16_6ms{0};// 15.0ms ~ 16.66ms (高负载区间)
    std::atomic<uint64_t> bucket_overrun{0};      // > 16.66ms (严重超载超时)
};
```

### 5.2 参考负载水位线与调度措施

```
[ 水平 1: 正常绿色 (Green < 70% 负载) ] ────► 按所选模型频率与预算运行
                     │ (单帧耗时持续 > 12.0ms)
                     ▼
[ 水平 2: 黄色 (Yellow 70%~85% 负载) ] ─────► 选择契约允许的步长、误差或具象化配置
                     │                        延后可延后任务，继续处理到期义务
                     │ (单帧耗时持续 > 15.0ms)
                     ▼
[ 水平 3: 红色 (Red > 85% 负载) ] ──────────► 拒绝新增超预算任务，必要时保留最后有效边界
                                              返回具体等待或失败及恢复入口
```

改变步长、暂停行为搜索和抽象转换前，检查身份、行动阶段、资源预约、远端关系、到期事件、保留查询及误差预算。配置允许 60Hz 转 30Hz 或降低 Boids、GOAP 计算频率时，记录转换和恢复条件。无法满足契约时维持原有效状态，并按世界时间与等待政策处理。

---

## 6. 测试用例与环境 (Conformance Test Fixtures)

### 6.1 真实 10,000 帧连续 60Hz 运行延迟抖动断言 (Test Fixture: 10k Frame Jitter Benchmark)
- **测试环境**：Linux x86_64, 8 核 CPU, 16GB 物理内存，单节点 Dedicated Server；
- **测试配置**：在 256MB 静态内存中加载 100,000 实体（2,000 个在视口内执行 60Hz 运动、CCD 碰撞、视听求交与网络广播），连续执行 10,000 帧；
- **断言门禁**：
  1. 10,000 帧全量统计中，**P99 延迟严格 $< 12.0\text{ms}$**；
  2. 最大单帧峰值耗时严格 $\le 16.666\text{ms}$（超时率恒等于 $0.0\%$）；
  3. 单帧调度抖动标准差 $\sigma_{\text{jitter}} \le 50.0\,\mu\text{s}$。

### 6.2 真实 256MB 静态物理内存上限与零泄漏门禁 (Test Fixture: 256MB Memory Cap)
- **测试配置**：通过 `getrusage(RUSAGE_SELF)` 采样常驻内存集（Resident Set Size, RSS）；
- **断言门禁**：
  1. 在高负载运行 10,000 帧后，全进程物理常驻内存严格 $\le 256.0\text{MB}$；
  2. AddressSanitizer 与 Valgrind 运行时检测检出内存泄漏恒等于 $0\,\text{Bytes}$。

### 6.3 真实 1,000,000 次数据包变异模糊测试 (Test Fixture: 1M Mutation Fuzzing)
- **测试配置**：对真实二进制 Spec 26 PDU 协议帧执行 100 万次单比特翻转与多比特噪声注入；
- **断言门禁**：
  1. 协议反序列化层对损坏数据包的拦截率达到严格的 $\mathbf{100.0\%}$；
  2. 无任何因数据包异常导致的进程崩溃（SIGSEGV / SIGABRT）或越界读写。
