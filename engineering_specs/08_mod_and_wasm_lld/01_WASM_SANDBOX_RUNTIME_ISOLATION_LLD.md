# [WorldLoom-SPEC-LLD-M01] Layer-M WebAssembly (Wasm) 沙箱运行时与内存安全隔离详细设计说明书 (Wasm Sandbox Runtime & Memory Isolation - Low-Level Design)

> **文档唯一编号**：`WorldLoom-SPEC-LLD-M01`  
> **文档修订**：`v1.1.0`  
> **WorldLoom 设计依据**：`docs/design/12-mod-plugin-world-package.md`, `docs/design/02-five-layer-architecture.md`, `docs/design/07-driver-algorithm-framework.md`  
> **工程依赖**：`[Ref: WorldLoom-SPEC-REQ-001 §3 FR-M03]`, `[Ref: WorldLoom-SPEC-REQ-002 §3.1]`, `[Ref: WorldLoom-SPEC-REQ-008 §1.1, §2.1]`, `[Ref: WorldLoom-SPEC-ARCH-001 §1, §5]`, `[Ref: WorldLoom-SPEC-ICD-003 §1~§4]`, `[Ref: WorldLoom-SPEC-LLD-D01 §1~§3]`  

---

## 1. WebAssembly 线性内存隔离与沙箱代数形式化 (Wasm Linear Memory & Formal Isolation)

本规格定义 Wasm 运行适配的内存、计量及宿主调用要求。现有 [wasm_sandbox.hpp](../../src/package/include/worldloom/package/wasm_sandbox.hpp) 提供线性内存、页增长、显式燃油及运行状态辅助接口，字节码加载、指令执行和终止由具体宿主执行器适配。执行能力及验证结果分别关联实际引擎、绑定和配置，依据见[执行环境契约](../../docs/design/07-driver-algorithm-framework.md#10-执行环境与故障边界)。

### 1.1 内存安全沙箱公理与页边界约束 (Memory Bounds Axiom)
采用 Wasm 执行配置的 Mod 使用独立线性内存和获准宿主导入，运行器负责模块及指令校验、越界 Trap 和资源限制。宿主构造数据视图及文件、网络和工具绑定，按实际权限、接口范围和故障能力检查。

- **线性内存页结构（Linear Memory Pages）**：  
  Wasm 线性内存以 $64\,\text{KB}$（$65,536\,\text{Bytes}$）为基本分页单位。
- **最大内存配额形式化**：
  $$\text{Memory}_{\text{wasm}} = N_{\text{pages}} \times 64\,\text{KB}, \quad N_{\text{pages}} \le N_{\text{max\_pages}} = 256 \quad (\text{单个 Mod 内存上限 } 16.0\,\text{MB})$$
- **地址越界拦截不变式（Out-Of-Bounds Invariant）**：
  对于沙箱内任何内存访问地址 $Addr_{\text{offset}}$ 及访问长度 $Len$：
  $$\forall Addr_{\text{offset}}, \ Len > 0: \quad Addr_{\text{offset}} + Len \le N_{\text{pages}} \times 65536 \implies \text{ValidAccess} \quad (\text{否则触发 Wasm Trap 异常})$$

```
[ 宿主进程物理内存空间 (Host Dedicated Server) ]
                  │
                  ▼ 通过 Wasm Engine 映射独立的线性内存段
+───────────────────────────────────────────────────────────────────────────────────────────────────+
| 单个 Mod 专属 16MiB 线性内存空间 [0x00000000, 0x01000000)                                      |
| [ 静态只读数据段 .rodata ] [ 栈空间 Stack (2MB) ] [ 堆空间 Heap (可动态扩展至 16MB 上限) ]           |
+───────────────────────────────────────────────────────────────────────────────────────────────────+
  (实际执行器通过指令检查、边界检查或保护页实现所声明的线性内存访问限制)
```

---

## 2. 指令燃油 (Fuel) 计量与 CPU 周期防死循环熔断机制 (Instruction Fuel Metering)

### 2.1 燃油配额与消耗代数模型 (Fuel Consumption Model)
采用指令计量的执行配置在具体引擎中对实际指令路径计量，并将宿主调用纳入对应资源限制。

$$\text{Fuel}_{\text{remain}}(k) = \text{Fuel}_{\text{budget}} - \sum_{i=1}^k \text{Cost}(Inst_i)$$

- **标准燃油开销常数表**：
  - 基础标量算术/位运算指令（`i32.add`, `f32.mul`, `i32.xor`）：消耗 $1\,\text{Fuel}$；
  - 内存加载/存储指令（`i32.load`, `f32.store`）：消耗 $3\,\text{Fuel}$；
  - 控制流与循环跳转指令（`br`, `br_if`, `loop`）：消耗 $2\,\text{Fuel}$；
  - 跨层 Host Call 宿主调用：消耗 $10\,\text{Fuel}$。
- **单帧燃油配额公理**：  
本参考配置为单个 Mod 分配 $\text{Fuel}_{\text{budget}} = 1,000,000\,\text{units}$。引擎适配声明实际指令及宿主调用计量、预算耗尽和终止方式，实际运行时间按平台和工作负载单独测量。现有 `ConsumeFuel` 在请求消耗达到剩余预算时耗尽余额、记录 `ERR_WASM_FUEL_EXHAUSTED` 并暂停本实例，后续执行按其真实状态及恢复入口处理。

---

## 3. 紧凑沙箱上下文数据结构与内存排布 (Wasm Sandbox Memory Layout)

### 3.1 沙箱实例结构体 (WasmSandboxInstancePOD: 64 Bytes)

```cpp
enum class ModRuntimeState : uint8_t {
    STATE_UNINITIALIZED = 0x00,
    STATE_ACTIVE_RUNNING= 0x01,
    STATE_PAUSED        = 0x02,
    STATE_DISABLED_TRAP = 0x03  // 连续熔断已禁用
};

#pragma pack(push, 1)
struct alignas(64) WasmSandboxInstancePOD {
    uint32_t        mod_id;                  // Mod 唯一整型 ID (4B)
    uint32_t        mod_version_hash;        // Mod 编译字节码 SHA-256 截断哈希 (4B)
    uint16_t        allocated_pages;         // 当前分配的 64KB 内存页数 (2B)
    uint16_t        max_allowed_pages;       // 最大允许的内存页数 (256 = 16MB) (2B)
    uint64_t        fuel_budget_per_tick;    // 单帧燃油基准配额 (8B)
    uint64_t        fuel_consumed_last_tick; // 上一帧实际消耗燃油 (8B)
    ModRuntimeState runtime_state;           // 运行时状态机枚举 (1B)
    uint8_t         consecutive_trap_count;  // 连续触发 Trap 计数器 (1B)
    uint16_t        reserved_flags;          // 标志位 (2B)
    uint64_t        linear_memory_base_ptr;  // 宿主虚拟地址空间中的线性内存基址 (8B)
    uint8_t         reserved_padding[24];    // 严格填充补齐至 64 字节 (24B)
};
#pragma pack(pop)
static_assert(sizeof(WasmSandboxInstancePOD) == 64, "WasmSandboxInstancePOD must be exactly 64 bytes");
static_assert(alignof(WasmSandboxInstancePOD) == 64, "WasmSandboxInstancePOD must have 64-byte alignment");
```

---

## 4. Host Call API 与安全切片传递规范 (Host Call ABI Boundary)

沙箱与宿主之间严禁直接传递 C++ 裸指针，所有跨边界数据传输必须通过偏移量与定长切片：

```cpp
// 宿主导出给 Wasm 沙箱的通用 Host Call 函数原型
extern "C" {

// 1. 读取组件切片数据: 读取目标实体的 Transform 数据
int32_t host_get_transform(
    uint32_t entity_idx,
    uint32_t entity_gen,
    uint32_t out_wasm_offset,
    uint32_t max_bytes
) noexcept;

// 2. 发射原子状态变更补丁 (推入当前线程的 BufferedPatchSet)
int32_t host_emit_atomic_patch(
    uint32_t in_wasm_patch_offset,
    uint32_t patch_len
) noexcept;

// 3. 记录沙箱结构化日志
void host_log_message(
    uint32_t log_level,
    uint32_t str_wasm_offset,
    uint32_t str_len
) noexcept;

}
```

---

## 5. 错误矩阵、安全断言与边界守卫 (Error Matrix & Safety Bounds)

| 错误代码 (Spec 28) | 触发判定条件 | 发生子系统/算子 | 严重级别 | 系统降级与自愈策略 |
|---|---|---|---|---|
| `ERR_WASM_FUEL_EXHAUSTED` | 实际燃油请求耗尽剩余预算 | Layer-M / 运行适配 | P1 (High) | 辅助实例暂停，字节码执行器按声明能力终止本次执行，候选和持久状态按其实际阶段恢复。 |
| `ERR_WASM_MEMORY_ACCESS_VIOLATION` | 宿主绑定或执行器检测到越界访问 | Layer-M / 运行适配 | P0 (Critical) | 保存实际失败及 Trap，原始内存读写辅助入口返回各自的失败结果，模型状态按声明的恢复边界处理。 |
| `STATE_DISABLED_TRAP` | 累计连续异常达到 3 次，期间成功帧按接口重置计数 | Layer-M / ModManager | P1 (High) | 实例进入禁用状态，后续接续或替换核对有效状态、权限及世界采用条件。 |

---

## 6. 测试用例与环境 (Conformance Test Fixtures)

### 6.1 线性内存 16MB 边界内安全读写与越界 Trap 拦截测试夹具 (Test Fixture: Memory Bounds Trap)
- **测试配置**：
  - 加载包含内存读写测试的 Wasm 模块（分配 16 页 = 1MB）；
  - 测试用例 1: 写入偏移 `0x000F0000`（合法范围内）；
  - 测试用例 2: 试图写入偏移 `0x02000000`（32MB，严重越界）；
- **断言门禁**：
  1. 用例 1 读写正常，数据一致性 $100\%$；
  2. 用例 2 立即被 Wasm 引擎捕获抛出 `Out-Of-Bounds Trap`，宿主未发生崩溃或内存污染。

### 6.2 死循环 Wasm 代码指令燃油熔断夹具 (Test Fixture: Infinite Loop Fuel Metering)
- **测试配置**：
  - 注入包含 `loop { br 0; }` 死循环字节码的恶意 Mod，配额 $1,000,000\,\text{Fuel}$；
- **断言门禁**：
   1. 按具体引擎的指令及宿主调用成本累计计量，达到 $1,000,000$ 燃油预算时触发相应终止，分别记录指令数、计量及真实阶段。
  2. 单核执行耗时严格限制在 $\le 1.05\,\text{ms}$，未阻塞宿主主循环。

### 6.3 64 个 Mod 并发沙箱实例 60Hz 步进压测门禁 (Test Fixture: 64 Mods Sandbox Stress)
- **测试配置**：
  - 场景同时挂载 64 个活跃 Mod 沙箱实例，单帧并发执行状态读取与补丁输出；
- **断言门禁**：
  1. 64 个 Mod 全量调度步进总耗时严格 $\le 0.85\,\text{ms}$（单核耗时）；
  2. 物理内存常驻稳定在 $\le 64.0\text{MB}$，AddressSanitizer 检出内存泄漏恒等于 $0\,\text{Bytes}$。

辅助内存及显式扣费检查和真实字节码执行分别形成验收结果。运行器接入覆盖模块加载、指令计量、宿主调用等待、越界及终止，时间指标使用固定平台实测，设计轨迹见 [EX-EXEC-05](../../docs/design/30-contrasting-world-specifications.md#ex-exec-05--内存和燃油检查的验收范围)。
