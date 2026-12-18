# [WorldLoom-SPEC-QA-003] 性能基准压测与性能剖析套件详细设计说明书 (Performance Benchmark & Profiling Suite - Low-Level Design)

> **文档唯一编号**：`WorldLoom-SPEC-QA-003`  
> **文档修订**：`v1.0.0`  
> **WorldLoom 设计依据**：`docs/design/16-observability-benchmark-security.md`, `docs/design/18-reference-implementation-roadmap.md`, `docs/design/19-engine-function-matrix.md`  
> **工程依赖**：`[Ref: WorldLoom-SPEC-REQ-001 §4]`, `[Ref: WorldLoom-SPEC-REQ-008 §1.1~§2.2]`, `[Ref: WorldLoom-SPEC-ARCH-001 §1~§5]`, `[Ref: WorldLoom-SPEC-LLD-X01 §1~§4]`, `[Ref: WorldLoom-SPEC-LLD-D07 §1~§4]`, `[Ref: WorldLoom-SPEC-LLD-M05 §1~§4]`  

---

## 1. 性能基准测试体系与微秒级时间预算分配模型 (Microsecond Frame Budget Formalism)

### 1.1 60Hz 单帧 16,666.6μs 阶段预算分配形式化 (Phase Budget Invariants)
WorldLoom Dedicated Server 严格遵循 60Hz 物理权威时钟，单帧执行时间预算强制执行微秒级阶段硬隔离：

$$\sum_{i=1}^6 T_{\text{phase}, i} \le 16,666.6\,\mu\text{s} \quad (16.666\,\text{ms})$$

```
+───────────────────────────────────────────────────────────────────────────────────────────────────+
|               60Hz 权威单帧执行微秒级预算拆解表 (严格单向 Kahn DAG 拓扑执行)                        |
+────┬─────────────────────────────┬──────────────┬─────────────────────────────────────────────────+
| 阶段| 阶段名称                    | 预算上限 (μs)| 承载子系统与关键算法算子                        |
+────┼─────────────────────────────┼──────────────┼─────────────────────────────────────────────────+
| S1 | 网络指令摄入与 Spec 26 校验  | 2,000.0 μs   | 二进制反序列化、CRC 校验、1024 槽位去重窗口     |
| S2 | 空间感知层视锥与遮挡计算    | 3,000.0 μs   | 视锥多边形裁剪、BVH LOS 射线检测、声学衰减广播  |
| S3 | 驱动层物理与环境算法求解    | 5,000.0 μs   | Minkowski CCD、2D 浅水方程 SWE、Boids 空间哈希  |
| S4 | 内核 OCC 事务仲裁与状态推导  | 2,500.0 μs   | Bloom Filter 冲突仲裁、LocalDelta 幺半群合并    |
| S5 | 叙事智能体决策与 Token 编译 | 2,500.0 μs   | GOAP 逆向 A*、MSNT 分支修剪、Token 上下文编译   |
| S6 | 网络增量序列化与 AOI 广播   | 1,666.6 μs   | DeltaBlock 增量组包、1400B MTU 打包、UDP 发送   |
+────┴─────────────────────────────┴──────────────┴─────────────────────────────────────────────────+
```

### 1.2 性能度量统计学指标公式 (Statistical Metrics Formulation)
对于连续采样的 $N$ 个物理帧序列 $\{t_1, t_2, \dots, t_N\}$（$t_k$ 单位：$\mu\text{s}$）：
1. **百分位数指标**：
   $$P_{50} \le 12,000.0\,\mu\text{s}, \quad P_{90} \le 14,000.0\,\mu\text{s}, \quad P_{99} \le 15,500.0\,\mu\text{s}, \quad P_{99.9} \le 16,666.6\,\mu\text{s}$$
2. **帧间隔抖动方差（Jitter Variance）**：
   $$\sigma^2_{\text{frame}} = \frac{1}{N} \sum_{k=1}^N \left( t_k - \bar{t} \right)^2 \le 0.05\,\text{ms}^2$$
3. **超时帧率（Overrun Rate）**：
   $$\text{Rate}_{\text{overrun}} = \frac{1}{N} \sum_{k=1}^N \mathbb{I}(t_k > 16,666.6\,\mu\text{s}) \le 0.01\% \quad (\text{万分之一以内})$$

---

## 2. 极限全负载压测套件架构 (Extreme Full-Load Benchmark Harness)

### 2.1 三大核心高负载压力测试场景 (Three Critical Benchmark Scenarios)

```
+───────────────────────────────────────────────────────────────────────────────────────────────────+
| 场景 A: 2,000 活跃刚体密集碰撞堆叠                                                                |
| 空间范围: 200m x 200m 竞技场                                                                      |
| 负载内容: 2,000 个胶囊体/球体高频碰撞、GJK/EPA 迭代、Newton-Euler 冲量求解                        |
| 门禁指标: 物理阶段单帧耗时严格 <= 4.5ms，单帧总耗时 <= 13.5ms (60Hz 满帧运行)                     |
+───────────────────────────────────────────────────────────────────────────────────────────────────+
| 场景 B: 10,000+ Boids 空间哈希群聚协同                                                            |
| 空间范围: 1024m x 1024m 开放空间                                                                 |
| 负载内容: 65,536 桶空间哈希网格、基数排序、SIMD AVX-512 群聚三法则与动态避障                      |
| 门禁指标: Boids 阶段单帧耗时严格 <= 0.65ms (单核耗时)                                             |
+───────────────────────────────────────────────────────────────────────────────────────────────────+
| 场景 C: 1,000 客户端并发 60Hz DeltaBlock 广播网络压测                                             |
| 空间范围: 四叉树 9 宫格订阅网格                                                                   |
| 负载内容: 1,000 客户端增量组包、1400B MTU 严格封包、单遍序列化零拷贝广播                          |
| 门禁指标: 广播组包总耗时 <= 0.45ms，单客户端带宽 <= 32.5KB/s                                      |
+───────────────────────────────────────────────────────────────────────────────────────────────────+
```

---

## 3. 硬件级内存分析与零泄漏门禁 (Zero-Leakage & 256MB Budget Validation)

### 3.1 256MB 静态物理内存分块预算矩阵 (Memory Allocation Layout)

| 内存分块 | 预算上限 | 数据结构与对齐方式 | 内存管理策略 |
|---|---|---|---|
| **Layer-K 内核** | **64.0 MB** | Sparse-Set ECS、EntityHandle 无锁环、64B Cache 对齐 | 启动时全局连续预分配，零动态分配 |
| **Layer-D 驱动** | **32.0 MB** | 双缓冲元胞场（Wildfire 16MB + SWE 16MB）、64B 对齐 | 静态 Ping-Pong 内存块 |
| **Layer-S 感知** | **16.0 MB** | 视锥多边形池、BVH 树节点、SPSC 环形队列（512KB） | 定长连续内存池 |
| **Layer-N 叙事** | **64.0 MB** | 128 槽位记忆库、MSNT 树节点、Token 缓冲区 | 槽位定长复用，零堆碎片 |
| **Layer-X 网络** | **32.0 MB** | 四叉树节点空间池（384KB）、1400B MTU 发包缓冲区 | 环形缓冲区，原位覆盖 |
| **系统预留与运行时** | **48.0 MB** | Wasm 线性内存页、遥测环形缓冲区（4.0MB）、日志队列 | 静态预留常驻 |
| **全系统总计** | **256.0 MB** | **严格常驻物理内存（RSS）** | **运行时动态 malloc/free 调用恒等于 0** |

---

## 4. 紧凑基准测试报告结构体与采样器实现 (Benchmark Reporter POD & Sampler)

### 4.1 基准测试结果结构体 (BenchmarkReportPOD: 64 Bytes)

```cpp
#pragma pack(push, 1)
struct alignas(64) BenchmarkReportPOD {
    uint64_t total_sampled_frames;       // 采样总帧数 (8B)
    uint32_t p50_frame_time_us;          // P50 帧耗时微秒 (4B)
    uint32_t p90_frame_time_us;          // P90 帧耗时微秒 (4B)
    uint32_t p99_frame_time_us;          // P99 帧耗时微秒 (4B)
    uint32_t max_frame_time_us;          // 单帧最大尖峰微秒 (4B)
    uint32_t overrun_frame_count;        // 超时帧（>16.66ms）数量 (4B)
    uint32_t min_frame_time_us;          // 最小单帧耗时微秒 (4B)
    uint64_t memory_rss_bytes;           // 物理常驻内存字节数 (8B)
    uint64_t memory_leak_bytes;          // 内存泄漏检测字节数 (恒等于0) (8B)
    float    average_fps;                // 平均帧率 FPS (4B)
    uint8_t  reserved_padding[12];       // 严格填充补齐至 64 字节 (12B)
};
#pragma pack(pop)
static_assert(sizeof(BenchmarkReportPOD) == 64, "BenchmarkReportPOD must be exactly 64 bytes");
static_assert(alignof(BenchmarkReportPOD) == 64, "BenchmarkReportPOD must have 64-byte alignment");
```

### 4.2 高精性能剖析采样器实现 (Profiling Sampler Implementation)

```cpp
template <size_t kMaxSamples = 36000> // 支持连续 10 分钟单帧采样
class HighPrecisionProfiler {
public:
    HighPrecisionProfiler() noexcept : sample_count_(0), overrun_count_(0) {}

    inline void RecordFrameSample(uint32_t frame_duration_us) noexcept {
        if (sample_count_ < kMaxSamples) {
            samples_[sample_count_++] = frame_duration_us;
        }
        if (frame_duration_us > 16666) {
            overrun_count_++;
        }
    }

    [[nodiscard]] BenchmarkReportPOD GenerateReport(uint64_t current_rss_bytes, uint64_t leak_bytes) noexcept {
        BenchmarkReportPOD rep{};
        rep.total_sampled_frames = sample_count_;
        rep.overrun_frame_count = overrun_count_;
        rep.memory_rss_bytes = current_rss_bytes;
        rep.memory_leak_bytes = leak_bytes;

        if (sample_count_ == 0) return rep;

        // 原位排序计算精确百分位数
        std::sort(samples_.begin(), samples_.begin() + sample_count_);

        rep.min_frame_time_us = samples_[0];
        rep.p50_frame_time_us = samples_[sample_count_ * 50 / 100];
        rep.p90_frame_time_us = samples_[sample_count_ * 90 / 100];
        rep.p99_frame_time_us = samples_[sample_count_ * 99 / 100];
        rep.max_frame_time_us = samples_[sample_count_ - 1];

        uint64_t sum_us = 0;
        for (size_t i = 0; i < sample_count_; ++i) sum_us += samples_[i];
        float avg_us = static_cast<float>(sum_us) / static_cast<float>(sample_count_);
        rep.average_fps = 1'000'000.0f / avg_us;

        return rep;
    }

private:
    std::array<uint32_t, kMaxSamples> samples_;
    size_t sample_count_;
    uint32_t overrun_count_;
};
```

---

## 5. 错误矩阵、安全断言与边界守卫 (Error Matrix & Safety Bounds)

| 错误代码 (Spec 28) | 触发判定条件 | 发生子系统/算子 | 严重级别 | 系统降级与自愈策略 |
|---|---|---|---|---|
| `ERR_BENCHMARK_FRAME_OVERRUN_DETECTED` | 超时帧比例超过 $0.01\%$ 上限 | Layer-X / QA | P1 (High) | 触发性能剖析警报，定位并热替换高耗时模块。 |
| `ERR_BENCHMARK_MEMORY_BUDGET_EXCEEDED` | 物理内存常驻超过 256.0MB 上限 | Layer-P / QA | P0 (Critical) | 强制收缩低频缓存，阻断系统级 OOM 崩溃。 |
| `ERR_BENCHMARK_ASAN_LEAK_DETECTED` | AddressSanitizer 检出内存泄漏 $> 0\text{B}$ | Build / CI | P0 (Critical) | CI 自动化门禁直接阻断合并，拒绝构建发布。 |
| `ERR_BENCHMARK_JITTER_TOO_HIGH` | 帧间隔方差 $\sigma^2 > 0.05\,\text{ms}^2$ | Layer-X / Profiler | P1 (High) | 调整 P-I 时钟漂移比例增益，优化自旋锁配额。 |

---

## 6. 测试用例与环境 (Conformance Test Fixtures)

### 6.1 3,600 帧混合全负载基准测试夹具 (Test Fixture: 3600 Frames Full-Load Stress)
- **测试配置**：
  - 场景同时激活：2,000 个动态刚体碰撞 + 10,000 个 Boids 粒子 + $1024 \times 1024$ 元胞野火/浅水场 + 1,000 个虚拟网络客户端；
  - 连续运行 3,600 帧（严格 $60.0\text{s}$）；
- **断言门禁**：
  1. P50 帧耗时严格 $\le 12.5\,\text{ms}$，P99 帧耗时严格 $\le 15.2\,\text{ms}$，最大单帧耗时 $\le 16.5\,\text{ms}$；
  2. 超时帧数严格为 0（`overrun_frame_count == 0`，0 丢帧 60Hz 满帧运行）。

### 6.2 连续 100,000 帧长周期内存零泄漏测试夹具 (Test Fixture: 100k Frames Zero-Leak Invariant)
- **测试配置**：
  - 在启用了 AddressSanitizer (`-fsanitize=address,undefined`) 的构建环境下，全负载连续演化 100,000 帧（约 28 分钟）；
- **断言门禁**：
  1. 物理常驻内存稳定在 $\le 256.0\,\text{MB}$，内存波动方差 $\le 0.01\,\text{MB}$；
  2. 进程正常退出时，AddressSanitizer 检出内存泄漏恒等于 $0\,\text{Bytes}$（绝对 0 泄漏）。

### 6.3 帧耗时微秒级阶段拆解剖析校验夹具 (Test Fixture: Phase Microsecond Profiling)
- **测试配置**：
  - 单帧高精剖析各阶段实际耗时占比；
- **断言门禁**：
  1. 阶段 1 网络摄入 $\le 1.8\,\text{ms}$；
  2. 阶段 2 空间感知 $\le 2.8\,\text{ms}$；
  3. 阶段 3 驱动算法 $\le 4.8\,\text{ms}$；
  4. 阶段 4 内核 OCC 仲裁 $\le 2.2\,\text{ms}$；
  5. 阶段 5 叙事决策 $\le 2.2\,\text{ms}$；
  6. 阶段 6 网络广播 $\le 1.5\,\text{ms}$；
  7. 各阶段严格满足预定微秒级预算配额，无单一子系统耗时越界。
