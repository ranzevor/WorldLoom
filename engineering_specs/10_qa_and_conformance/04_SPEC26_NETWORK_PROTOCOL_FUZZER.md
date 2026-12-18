# [WorldLoom-SPEC-QA-004] Spec 26 二进制协议 Fuzzing 与畸形包鲁棒性测试套件详细设计说明书 (Spec 26 Binary Protocol Fuzzing & Malformed Packet Robustness Suite - Low-Level Design)

> **文档唯一编号**：`WorldLoom-SPEC-QA-004`  
> **文档修订**：`v1.0.0`  
> **WorldLoom 设计依据**：`docs/design/26-protocol-normative-specification.md`, `docs/design/16-observability-benchmark-security.md`, `docs/design/14-server-and-network.md`, `docs/design/18-reference-implementation-roadmap.md`  
> **工程依赖**：`[Ref: WorldLoom-SPEC-REQ-001 §3 FR-P01]`, `[Ref: WorldLoom-SPEC-REQ-002 §2.1, §4]`, `[Ref: WorldLoom-SPEC-REQ-008 §3.1]`, `[Ref: WorldLoom-SPEC-ARCH-001 §1, §5]`, `[Ref: WorldLoom-SPEC-ICD-001 §1~§4]`, `[Ref: WorldLoom-SPEC-ICD-002 §1~§4]`, `[Ref: WorldLoom-SPEC-LLD-X01 §1~§3]`, `[Ref: WorldLoom-SPEC-LLD-X06 §1~§4]`  

---

## 1. Spec 26 协议 Fuzzing 理论与覆盖引导变异代数模型 (Coverage-Guided Fuzzing Formalism)

### 1.1 协议鲁棒性不变性公理 (Robustness Invariant)
在 WorldLoom 外部网络服务层（Layer-X），服务端必须在面对任意不受信的外部二进制数据流（包括畸形格式、随机噪声、单比特反转、恶意超长载荷与符号边界攻击）时，按以下规则校验输入，拒绝非法帧并保护解析状态：

$$\forall \mathbf{b} \in \{0, 1\}^*, \quad \text{ExecuteDeserializer}(\mathbf{b}) \in \{ \text{Status::Success}(\text{ValidPDU}), \ \text{Status::Rejected}(\text{ErrorCode}) \}$$

- **严禁发生任何未捕获异常、段错误（`SIGSEGV`）、总线错误（`SIGBUS`）或浮点异常（`SIGFPE`）**。

### 1.2 符号变异算子代数空间 (Mutation Operator Algebra)
Fuzzer 变异引擎对种子语料库（Seed Corpus）按以下代数算子进行多阶组合变异：

1. **位与字节反转（Bit/Byte Flip）**：$\mathcal{M}_{\text{flip}}(P, \text{pos}, k) \implies P[\text{pos}] \leftarrow P[\text{pos}] \oplus (1 \ll k)$；
2. **边界极值整数注入（Boundary Integer Injection）**：在任意偏移处注入 `0x00`, `0x7F`, `0x80`, `0xFF`, `0x7FFF`, `0x8000`, `0xFFFF`, `0x7FFFFFFF`, `0x80000000`, `0xFFFFFFFF`；
3. **畸形浮点数注入（Malformed IEEE 754 Floats）**：注入 Signaling NaN (`0x7F800001`)、Quiet NaN (`0x7FC00000`)、$\pm\infty$ (`0x7F800000`, `0xFF800000`) 及次正规数（Subnormals）；
4. **变长块截断与膨胀（Chunk Splice & Resize）**：随机删除、插入或复制 $1 \sim 4096$ 字节碎片。

---

## 2. 多层级畸形网络包注入向量与靶向攻击测试矩阵 (Malformed Attack Vector Matrix)

```
+───────────────────────────────────────────────────────────────────────────────────────────────────+
|                        Spec 26 二进制协议 Fuzzing 靶向攻击渗透矩阵                                  |
+────────────────────────────────┬──────────────────────────────────┬───────────────────────────────+
| 攻击向量类别                   | 具体变异特征与畸形构造           | 预期防御与拦截断言            |
+────────────────────────────────┼──────────────────────────────────┼───────────────────────────────+
| **Vector 1: 帧头破坏与伪造**   | 1. Magic 篡改 (非 0x574C4D31)    | 立即拦截，返回 ERR_MAGIC_ERR  |
|                                | 2. Version 越界 (0 或 > 1)       | 立即拦截，返回 ERR_VERSION_ERR|
|                                | 3. CRC32 校验和单比特篡改        | 立即拦截，返回 ERR_CRC_FAIL   |
+────────────────────────────────┼──────────────────────────────────┼───────────────────────────────+
| **Vector 2: 载荷长度与边界溢出**| 1. PayloadLen 声明 65535 但截断  | 拦截越界读，返回 ERR_TRUNCATED|
|                                | 2. 注入超长包 (> 1400B MTU)      | 截断丢弃，返回 ERR_MTU_EXCEED |
|                                | 3. 0 字节空载荷请求              | 安全解析空命令，无崩溃        |
+────────────────────────────────┼──────────────────────────────────┼───────────────────────────────+
| **Vector 3: 语义字段数值投毒** | 1. 坐标与速度注入 NaN / ±Inf     | 硬件位拦截，返回 ERR_VALUE_NAN|
|                                | 2. 坐标注入极大值 (X > 10^9 m)   | 空间边界拦截，返回 ERR_BOUNDS |
|                                | 3. 注入高频重复/回滚 SeqID       | 滑动窗口去重拦截，返回 ERR_DUP|
+────────────────────────────────┴──────────────────────────────────┴───────────────────────────────+
```

---

## 3. 紧凑 Fuzzing 驱动数据结构与内存排布 (Fuzzer Harness Layout)

### 3.1 模糊测试配置与崩溃报告结构体 (64-Byte POD Layout)

```cpp
#pragma pack(push, 1)
struct alignas(64) FuzzerTargetConfigPOD {
    uint32_t max_mutation_len;           // 单次变异最大字节数 (4B)
    uint64_t mutation_seed;              // 随机变异种子 (8B)
    uint32_t exec_timeout_us;            // 单次执行超时微秒 (默认 500μs) (4B)
    uint16_t fuzz_mode_flags;            // 模式位 (0x01: CORPUS_MUTATE, 0x02: DICTIONARY) (2B)
    uint64_t total_executions;           // 累计执行总轮数 (8B)
    uint32_t unique_crashes;             // 捕获的不重复崩溃计数 (4B)
    uint32_t unique_hangs;               // 捕获的超时卡死计数 (4B)
    uint8_t  reserved_padding[30];       // 严格填充补齐至 64 字节 (30B)
};
static_assert(sizeof(FuzzerTargetConfigPOD) == 64, "FuzzerTargetConfigPOD must be exactly 64 bytes");
static_assert(alignof(FuzzerTargetConfigPOD) == 64, "FuzzerTargetConfigPOD must have 64-byte alignment");

struct FuzzerCrashReportPOD {
    uint64_t crash_sample_hash;          // 导致崩溃的变异样本 SHA-256 (8B)
    uint32_t triggered_signal;           // 捕获的操作系统信号 (SIGSEGV/SIGABRT等) (4B)
    uint32_t sample_size_bytes;          // 样本字节长度 (4B)
    uint8_t  minimized_sample[256];      // 最小化复现字节片段 (256B)
};
#pragma pack(pop)
```

---

## 4. libFuzzer 集成测试 Harness 实现 (libFuzzer Target Implementation)

```cpp
#include <cstdint>
#include <cstddef>
#include <span>
#include <cmath>

// LLVM libFuzzer 标准入口函数 (需通过 -fsanitize=fuzzer,address,undefined 编译)
extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
    if (size == 0) return 0; // 忽略空输入

    // 1. 实例化 Layer-X 命令反序列化与严格校验器
    static CommandDeserializerValidator validator;
    ParsedCommandContextPOD parsed_ctx{};

    // 2. 执行二进制反序列化与三级校验门禁
    std::span<const uint8_t> raw_stream(data, size);
    bool is_valid = validator.DeserializeAndValidate(raw_stream, 1 /* session_idx */, parsed_ctx);

    if (is_valid) {
        // 3. 若通过三级校验，进一步模拟下发至内核执行管道，探测深层数值计算安全性
        if (parsed_ctx.header.cmd_type == 0x0001) { // CMD_MOVE_INTENT
            const float* move_data = reinterpret_cast<const float*>(parsed_ctx.inline_payload);
            float dx = move_data[0];
            float dy = move_data[1];

            // 严格断言：通过校验的输入绝对不得包含 NaN 或 Inf
            assert(!std::isnan(dx) && !std::isnan(dy) && "Sanitizer: NaN escaped validator!");
            assert(!std::isinf(dx) && !std::isinf(dy) && "Sanitizer: Inf escaped validator!");
            assert((dx * dx + dy * dy) <= 144.0001f && "Sanitizer: Over-speed escaped validator!");
        }
    }

    return 0; // 正常返回，指示无未捕获异常
}
```

---

## 5. 错误矩阵、安全断言与边界守卫 (Error Matrix & Safety Bounds)

| 错误代码 (Spec 28) | 触发判定条件 | 发生子系统/算子 | 严重级别 | 系统降级与自愈策略 |
|---|---|---|---|---|
| `ERR_FUZZ_CRASH_DETECTED` | 变异数据包引发 SIGSEGV / SIGABRT 异常 | Layer-X / Fuzzer | P0 (Critical) | 冻结执行现场，导出变异样本并阻断 CI 发布。 |
| `ERR_FUZZ_ASAN_BUFFER_OVERFLOW` | AddressSanitizer 检出堆/栈越界读写 | Layer-X / Codec | P0 (Critical) | 拦截有缺陷的指针偏移算子，生成最小复现用例。 |
| `ERR_FUZZ_UBSAN_UNDEFINED_BEHAVIOR` | UBSan 检出有符号整数溢出或空指针解引用 | Layer-X / Protocol | P0 (Critical) | 替换为显式 `std::clamp` 与强类型饱和算术。 |
| `ERR_FUZZ_HANG_TIMEOUT` | 单个样本反序列化解析耗时 $> 500\,\mu\text{s}$ | Layer-X / Parser | P1 (High) | 拦截潜在正则表达式/循环解析拒绝服务攻击（ReDoS）。 |

---

## 6. 测试用例与环境 (Conformance Test Fixtures)

### 6.1 10,000,000 次变异畸形包全量 Fuzzing 压测门禁 (Test Fixture: 10M Mutations Fuzzing Benchmark)
- **测试配置**：
  - 使用 LLVM libFuzzer 变异引擎对 Spec 26 二进制协议执行连续 10,000,000 次（一千万次）随机变异输入测试；
  - 开启 `-fsanitize=address,undefined` 严格内存破坏探测；
- **断言门禁**：
  1. 10,000,000 次变异解析总耗时严格 $\le 60.0\,\text{s}$（平均单次解析耗时 $\le 6.0\,\mu\text{s}$）；
  2. `unique_crashes` 严格等于 0，`unique_hangs` 严格等于 0；
  3. AddressSanitizer 报告 `0 errors, 0 memory leaks`。

### 6.2 畸形浮点数 (SNaN/QNaN/Inf) 全量遍历防御夹具 (Test Fixture: Malformed Floats Exhaustive Guard)
- **测试配置**：
  - 构造覆盖所有 IEEE 754 特殊位模式的 65,536 个畸形浮点数值包；
- **断言门禁**：
  1. 校验器 100% 精确识别并返回 `ERR_CMD_VALUE_NAN_INF`；
  2. 零非法浮点数穿透进入内核物理积分层，单次判定耗时 $\le 4.0\,\text{ns}$。

### 6.3 65KB 巨型畸形网络数据包溢出拦截夹具 (Test Fixture: 65KB Giant Packet Guard)
- **测试配置**：
  - 构造物理长度 $65,535\,\text{Bytes}$ 的畸形超长数据包，声明载荷长度与实际不一致；
- **断言门禁**：
  1. 校验器在首部解析阶段瞬间拦截（$\le 10.0\,\text{ns}$），拒绝后续内存拷贝；
  2. 物理内存常驻稳定在 $\le 2.0\text{MB}$，零缓冲区溢出，内存泄漏恒等于 $0\,\text{Bytes}$。
