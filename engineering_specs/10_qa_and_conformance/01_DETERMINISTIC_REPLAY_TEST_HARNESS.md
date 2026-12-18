# [WorldLoom-SPEC-QA-001] 确定性重放测试脚手架与物理一致性回归门禁详细设计说明书 (Deterministic Replay Test Harness & Physical Consistency Regression Gate - Low-Level Design)

> **文档唯一编号**：`WorldLoom-SPEC-QA-001`  
> **文档修订**：`v1.0.0`  
> **WorldLoom 设计依据**：`docs/design/15-persistence-replay-versioning.md`, `docs/design/16-observability-benchmark-security.md`, `docs/design/27-world-composition-and-conformance.md`, `docs/design/18-reference-implementation-roadmap.md`  
> **工程依赖**：`[Ref: WorldLoom-SPEC-REQ-001 §3 FR-K10]`, `[Ref: WorldLoom-SPEC-REQ-002 §2.1, §4]`, `[Ref: WorldLoom-SPEC-REQ-008 §1.1, §2.1]`, `[Ref: WorldLoom-SPEC-ARCH-001 §1, §5]`, `[Ref: WorldLoom-SPEC-LLD-K08 §1~§4]`, `[Ref: WorldLoom-SPEC-LLD-X01 §1~§3]`, `[Ref: WorldLoom-SPEC-LLD-P01 §1~§4]`  

---

## 1. 零漂移确定性重放代数公理与数学形式化 (Zero-Drift Determinism Axiom)

### 1.1 确定性演化定理形式化 (Determinism Theorem)
设初始世界物理快照为 $S_0$，输入指令时序流为 $\mathbf{U} = [\mathbf{u}_1, \mathbf{u}_2, \dots, \mathbf{u}_T]$，伪随机数种子为 $\text{Seed}_0$。对于任意物理执行周期 $T \in \mathbb{N}$，确定性重放状态转移函数 $\Phi$ 必须满足：

$$S_T = \Phi(S_0, \mathbf{U}, \text{Seed}_0)$$

- **比特级状态等价性公理（Bitwise State Equivalence Invariant）**：
  在任意兼容硬件平台（x86-64 与 ARM64）、任意操作系统（Linux / macOS / Windows）及任意编译器（GCC 13+ / Clang 17+）下：
  $$S_T^{(\text{replay})} \equiv S_T^{(\text{live})} \iff \text{SHA256}\left( S_T^{(\text{replay})} \right) == \text{SHA256}\left( S_T^{(\text{live})} \right)$$
- **浮点环境配置（IEEE 754 Strict Guardrails）**：
  - 严格开启编译选项 `-ffp-contract=off -fno-fast-math`；
  - 严禁使用 x87 80 位扩展浮点寄存器；
  - 严禁依赖平台非标数学库指令（如非确定性 `rsqrt` 近似指令）；
  - 三角函数与超越函数统一采用高精度确定性 C++20 查表与多项式逼近实现。

```
+───────────────────────────────────────────────────────────────────────────────────────────────────+
|                                确定性重放测试脚手架双轨执行与比对流水线                                 |
|   [ 初始快照 S_0 ] ──► [ 注入真实录制输入流 U(1...T) ] ──► 60Hz 权威执行 ──► [ 终态 S_T(Replay) ]  |
|                                                                                    │              |
|   [ 线上录制快照 S_T(Live) ] ◄─────────────────────────────────────────────────────┴── 比特级比对  |
|                               (若 SHA-256 根哈希完全一致: PASS; 若不一致: 触发 Divergence 诊断)      |
+───────────────────────────────────────────────────────────────────────────────────────────────────+
```

---

## 2. 确定性重放测试脚手架架构与流水线 (Harness Architecture & Pipeline)

### 2.1 录制与重放两阶段执行引擎 (Recording & Playback Pipeline)

```cpp
struct alignas(64) ReplayFrameSnapshotPOD {
    uint64_t current_tick;               // 世界 Tick 序号 (8B)
    uint8_t  merkle_root_hash[32];       // 全局状态 Merkle 树根 SHA-256 哈希 (32B)
    uint32_t active_entities_count;      // 活跃实体总数 (4B)
    uint32_t patch_count;                // 单帧生成的原子补丁总数 (4B)
    uint32_t crc32_checksum;             // 快照内存校验码 (4B)
    uint16_t flags;                      // 标志位 (2B)
    uint8_t  reserved_padding[10];       // 严格填充补齐至 64 字节 (10B)
};
static_assert(sizeof(ReplayFrameSnapshotPOD) == 64, "ReplayFrameSnapshotPOD must be 64 bytes");

struct alignas(64) DivergenceReportPOD {
    uint64_t divergence_tick;            // 分歧产生的首个 Tick (8B)
    uint32_t entity_idx;                 // 发生分歧的目标实体索引 (4B)
    uint16_t component_type_id;          // 目标组件 ID (2B)
    uint16_t field_offset;               // 目标字段偏移 (2B)
    uint64_t expected_raw_bits;          // 录制端期望的原始二进制比特 (8B)
    uint64_t actual_raw_bits;            // 重放端实际计算的二进制比特 (8B)
    uint8_t  divergence_type;            // 分歧类型 (1: POS, 2: VEL, 3: HEALTH, 4: EVENT) (1B)
    uint8_t  reserved_padding[31];       // 严格填充补齐至 64 字节 (31B)
};
static_assert(sizeof(DivergenceReportPOD) == 64, "DivergenceReportPOD must be 64 bytes");
```

---

## 3. 逐帧确定性验证与分歧探测算法实现 (Verification Algorithm Implementation)

```cpp
class DeterministicReplayHarness {
public:
    DeterministicReplayHarness() noexcept : diverged_(false) {}

    // 单帧重放步进与比对算子 (单次耗时 <= 15us)
    [[nodiscard]] bool VerifyFrameTick(
        uint64_t tick,
        const ReadOnlyKernelSnapshot& live_state,
        const ReplayFrameSnapshotPOD& recorded_snapshot,
        DivergenceReportPOD& out_divergence
    ) noexcept {
        // 1. 快速实体数量与补丁数比对
        if (live_state.active_entities_count != recorded_snapshot.active_entities_count) {
            out_divergence.divergence_tick = tick;
            out_divergence.divergence_type = 4;
            diverged_ = true;
            return false;
        }

        // 2. 计算当前内存状态的 SHA-256 Merkle 根哈希
        std::array<uint8_t, 32> current_hash = ComputeStateMerkleRoot(live_state);

        // 3. 比特级完全一致性比对
        if (std::memcmp(current_hash.data(), recorded_snapshot.merkle_root_hash, 32) != 0) {
            out_divergence.divergence_tick = tick;
            out_divergence.divergence_type = 1; // 状态分歧
            
            // 细粒度扫描定位首个不一致的实体与字段...
            LocateFirstDivergentField(live_state, recorded_snapshot, out_divergence);
            diverged_ = true;
            return false;
        }

        return true;
    }

private:
    std::array<uint8_t, 32> ComputeStateMerkleRoot(const ReadOnlyKernelSnapshot& snap) noexcept {
        // 增量计算全局状态哈希...
        std::array<uint8_t, 32> hash{};
        return hash;
    }

    void LocateFirstDivergentField(
        const ReadOnlyKernelSnapshot& snap,
        const ReplayFrameSnapshotPOD& expected,
        DivergenceReportPOD& report
    ) noexcept {
        // 顺序扫描实体组件表，定位到具体字段偏移...
    }

    bool diverged_;
};
```

---

## 4. CI/CD 自动化回归门禁与跨平台矩阵 (CI/CD Regression Gate & Platform Matrix)

```
+───────────────────────────────────────────────────────────────────────────────────────────────────+
|                    WorldLoom 自动化 CI/CD 确定性回归测试门禁 (Pull Request 阻断门禁)               |
+───────────────────────────────────┬───────────────────────────────────┬───────────────────────────+
| 矩阵测试节点 1: Linux x86-64      | 矩阵测试节点 2: macOS ARM64       | 矩阵测试节点 3: Windows x64 |
| (GCC 13, -O3, -ffp-contract=off)  | (Clang 17, -O3, Apple Silicon)    | (MSVC 2022, /fp:strict)   |
+───────────────────────────────────┴───────────────────────────────────┴───────────────────────────+
                                    │
                                    ▼ 运行 10,000 帧复杂物理集成用例 (包含野火/水文/CCD/Boids/AOI)
+───────────────────────────────────────────────────────────────────────────────────────────────────+
| 产出各平台 10,000 帧 Merkle Root 哈希清单 ──► 交叉哈希一致性比对校验                                 |
| [ Linux Hash == macOS Hash == Windows Hash ] ──► 记录逐位比较结果与首差位置                 |
| [ 出现任意 1 比特不一致 ] ──────────────────────► FAIL 自动阻断并输出 DivergenceReportPOD 报告     |
+───────────────────────────────────────────────────────────────────────────────────────────────────+
```

---

## 5. 错误矩阵、安全断言与边界守卫 (Error Matrix & Safety Bounds)

| 错误代码 (Spec 28) | 触发判定条件 | 发生子系统/算子 | 严重级别 | 系统降级与自愈策略 |
|---|---|---|---|---|
| `ERR_REPLAY_BITWISE_MISMATCH` | 重放状态与录制快照 Merkle 哈希不匹配 | QA / ReplayHarness | P0 (Critical) | 阻断 CI 流水线，输出首个分歧 Tick 的内存 Dump 报告。 |
| `ERR_REPLAY_SEED_DESYNC` | 随机数生成器调用次数或种子序列不同步 | QA / RNG | P0 (Critical) | 拦截执行，检查是否引入未受控的外部系统调用。 |
| `ERR_REPLAY_INPUT_STREAM_CORRUPTED`| 录制的输入帧文件 CRC 校验失败 | QA / InputLoader | P1 (High) | 终止测试并报告测试数据损坏。 |

---

## 6. 测试用例与环境 (Conformance Test Fixtures)

### 6.1 连续 10,000 帧多物理场长周期确定性重放测试夹具 (Test Fixture: 10k Frames Long-Run Replay)
- **测试配置**：
  - 场景装填 1024×1024 野火元胞场、水文浅水流动、2,000 智能体寻路与 10,000 Boids 群聚；
  - 录制运行 10,000 帧（严格演化 $166.6\,\text{s}$），随后重置并执行全量重放；
- **断言门禁**：
  1. 10,000 帧每帧的 Merkle 根哈希完全一致，分歧帧数严格等于 0；
  2. 终态快照 SHA-256 校验码比特级相同，单帧验证开销 $\le 15.0\,\mu\text{s}$。

### 6.2 注入 1 比特微小浮点扰动分歧拦截夹具 (Test Fixture: 1-Bit Divergence Interception)
- **测试配置**：
  - 在第 500 帧人为将实体 `#42` 的 `Position.x` 修改 `0.0000001f`（单精度浮点最低有效位扰动）；
- **断言门禁**：
  1. Harness 在第 500 帧瞬间捕获分歧，`VerifyFrameTick()` 严格返回 `false`；
  2. `out_divergence.entity_idx == 42`，`divergence_tick == 500`，精准定位到字段。

### 6.3 跨编译器与跨架构快照交叉验证压测门禁 (Test Fixture: Cross-Platform Determinism Stress)
- **测试配置**：
  - 在 Linux x86-64 (GCC 13) 与 macOS ARM64 (Clang 17) 分别执行相同输入流的 3,600 帧物理模拟；
- **断言门禁**：
  1. 双端生成的 3,600 帧快照哈希表完全匹配，跨平台浮点漂移量严格恒等于 $0.0\,\text{m}$；
  2. 物理内存常驻稳定在 $\le 8.0\text{MB}$，AddressSanitizer 检出内存泄漏恒等于 $0\,\text{Bytes}$。
