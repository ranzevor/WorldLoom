# [WorldLoom-SPEC-ICD-003] Layer-K 与 Layer-D 驱动层 ABI 接口控制说明书 (Layer-K & Layer-D Driver ABI - Interface Control Document)

> **文档唯一编号**：`WorldLoom-SPEC-ICD-003`  
> **文档修订**：`v1.1.0`  
> **WorldLoom 设计依据**：`docs/design/07-driver-algorithm-framework.md`, `docs/design/03-kernel-world-algebra.md`, `docs/design/02-five-layer-architecture.md`, `docs/design/26-protocol-normative-specification.md`  
> **工程依赖**：`[Ref: WorldLoom-SPEC-REQ-001 §2 AXIOM-007]`, `[Ref: WorldLoom-SPEC-REQ-001 §3 FR-D01~D02, FR-K07]`, `[Ref: WorldLoom-SPEC-REQ-005 §1]`, `[Ref: WorldLoom-SPEC-ARCH-001 §1, §5]`  

---

## 1. DriverABI 跨层物理执行边界与内存隔离模型 (Cross-Layer Memory Isolation Model)

### 1.1 架构单向隔离边界 (Unidirectional Isolation Boundary)
依据 AXIOM-007 模块所有权与协议边界，Layer-K 与 Layer-D 使用只读输入及候选补丁交换数据，执行位置、隔离及故障范围由[实际执行配置](../../docs/design/07-driver-algorithm-framework.md#10-执行环境与故障边界)声明。

1. **只读下行投影（Downward Read-Only Projections）**：Layer-K 仅向 Layer-D 暴露包含不可变切片（`std::span<const uint8_t>`）的执行上下文 `DriverExecutionContext`；
2. **原子上行补丁（Upward Atomic Mutation）**：Layer-D 严禁持有指向 Layer-K 内部可变数据结构的指针，所有物理、气象、寻路计算产生的状态修改必须封装为 `BufferedPatchSet`，在当前帧末集中提交至 Layer-K OCC 事务队列统一仲裁；
3. **物理线程边界**：主驱动物理管线在 Main Tick 物理主线程执行，耗时的环境场模拟与寻路重构任务分发至 Background Worker 线程池，线程间通信严格通过无锁环形队列。

```
+---------------------------------------------------------------------------------------------------+
| [Layer-K 内核代数状态机] (Sparse-Set ECS, WorldRevision, FactStore, 唯一写入者)                    |
+------------------------------------+--------------------------------------------------------------+
                                     │ 暴露只读快照切片 ReadOnlyKernelSnapshot (std::span<const T>)
                                     ▼
+---------------------------------------------------------------------------------------------------+
| [DriverABI 沙箱执行上下文] DriverExecutionContext (只读实体坐标、元胞微气候场、输入感知刺激)       |
+------------------------------------+--------------------------------------------------------------+
                                     │ 调用纯虚接口 Step(ctx, out_patches)
                                     ▼
+---------------------------------------------------------------------------------------------------+
| [Layer-D 驱动算法模块] (Minkowski CCD, Cellular Wildfire PDE, Dynamic NavMesh, Reynolds Boids)    |
+------------------------------------+--------------------------------------------------------------+
                                     │ 输出至线程独占原子补丁缓冲区 BufferedPatchSet
                                     ▼
+---------------------------------------------------------------------------------------------------+
| [Layer-K OCC 事务仲裁引擎] (读写集 Bloom Filter 比对 -> 原子提交推进 WorldRevision -> WAL 落盘)   |
+---------------------------------------------------------------------------------------------------+
```

---

## 2. 只读快照切片 `ReadOnlyKernelSnapshot` 内存布局与访问契约 (Snapshot Memory Layout)

### 2.1 快照切片结构体定义 (ReadOnlyKernelSnapshot Definition)

`ReadOnlyKernelSnapshot` 在本页表示宿主提供的逻辑只读投影。当前原生调用以 `DriverExecutionContext` 传递，确切定义位于 [driver_abi.hpp](../../src/driver/include/worldloom/driver/driver_abi.hpp)。该原生上下文为 128 字节、64 字节对齐，字段如下。

| 字段组 | 原生字段及含义 |
|---|---|
| 状态及时间 | `current_world_rev`、`execution_tick`、`delta_time`，分别表示修订、执行 Tick 和以秒计的模拟步长 |
| 实体及组件 | `active_entities_count`、`dense_handles`、`transform_slice`、`velocity_slice`，属于本次获准输入的只读范围 |
| 模型引用 | `cellular_field_read_ptr`、`spatial_bvh_read_ptr`、`custom_driver_config_ptr`，按实际类型和调用寿命解释 |
| 预留 | `reserved_padding`，按原生布局保留 |

输入由宿主持有或取得覆盖调用期的有效租约。跨进程及 Wasm 绑定声明可序列化字段、模式版本、复制及引用映射和确切依赖，按各自编码及执行配置检查。

### 2.2 类型安全只读组件提取 API (Type-Safe Component View API)

当前原生辅助入口 `ReadComponentFromContext<TComponent>(ctx, dense_idx)` 读取 `transform_slice`，检查实体数量、切片可容纳数量及类型对齐。宿主提供与所用组件类型一致的切片和模式，具体返回及生命周期见[驱动详细设计](../05_layer_d_driver_lld/01_DRIVER_ABI_SANDBOX_CONTEXT_LLD.md#22-类型安全只读组件提取-api-type-safe-component-read-api)。其他组件及跨进程投影通过所声明能力和模式读取，权限和依赖关联实际任务。

---

## 3. `BufferedPatchSet` 原子补丁缓冲区二进制内存排布与提交规范 (BufferedPatchSet Memory Layout)

### 3.1 单原子补丁结构体排布 (AtomicComponentPatch: 24 Bytes)

当前 `AtomicComponentPatch` 采用 24 字节紧凑原生布局，字段及操作枚举由 [driver_abi.hpp](../../src/driver/include/worldloom/driver/driver_abi.hpp)定义。

| 字段 | 字节数 | 含义 |
|---|---|---|
| `target_entity_idx`、`target_entity_gen` | 8 | 目标槽位及代际 |
| `component_type_id`、`field_offset` | 4 | 组件类型及字段字节偏移 |
| `op_code`、`data_type` | 2 | 操作及 `U8/U16/U32/U64/F32/F64` 数据类型 |
| `reserved_flags` | 2 | 预留标志，按实际采用配置解释 |
| `payload_value` | 8 | 原生标量联合载荷 |

`PatchOpCode` 提供 `PATCH_OP_SET_RAW`、`PATCH_OP_ADD_SCALAR`、`PATCH_OP_BIT_OR` 和 `PATCH_OP_BIT_AND`。宿主按字段模式核对偏移、宽度、类型、目标代际和操作范围，候选同时关联原模型、依赖及实际采用结果。跨进程编码按所选版本逐项映射。

### 3.2 定长线程独占补丁缓冲区容器 (BufferedPatchSet Container)

`BufferedPatchSet<16384>` 持有默认 16,384 条补丁的线程独占数组，`PushPatch` 在满容量时返回 false 并保留已有内容，`AsSpan` 读取已用范围，`Clear` 清空计数，`Size` 和 `Capacity` 返回实际数量及容量。`AsSpanMut`、下标及 `SetSize` 按宿主受控使用范围调用。

一次求值所需的完整补丁集合生成并通过检查后，才按共同采用边界处理。追加失败时返回容量及真实阶段，调整输入或预算后重新形成完整候选，原世界保留有效边界。

---

## 4. DriverABI 纯虚接口与生命周期状态机 (DriverABI Interface & Lifecycle FSM)

### 4.1 纯虚接口定义 (IDriverModule C++20 Definition)

`DriverInitParams` 使用 `uint32_t capability_id`、`uint32_t priority`、`const void* config_blob_ptr` 和 `size_t config_blob_size`。配置内容及所借用材料的类型、权限和寿命由对应任务与初始化契约声明。

`IDriverModule` 的 `Initialize(params)`、`Step(ctx, out_patches)` 和 `Shutdown()` 返回 `ErrorCode`，`GetCapabilityId` 和 `GetPriority` 返回 `uint32_t`，`GetDriverName` 返回 `string_view`。调用按公开接口的 `noexcept` 条件执行，故障隔离和强制终止由确切运行配置承担。

### 4.2 驱动模块生命周期状态机 (Driver Lifecycle FSM)

```
[ 0. 未加载 (UNLOADED) ] ──► [ 1. 初始化中 (INITIALIZING) ] ──► [ 2. 活跃运行 (ACTIVE_RUNNING) ]
                                                                             │
                                                                             ├─► [ 3. 热替换挂起 (HOT_SWAP_PENDING) ]
                                                                             │         │ (完成当前帧异步任务)
                                                                             │         ▼
                                                                             └─► [ 4. 安全注销 (RETIRED_SHUTDOWN) ]
```

---

## 5. 错误矩阵、安全断言与边界守卫 (Error Matrix, Safety Guards & Invariants)

| 接入诊断类别 | 触发判定条件 | 发生子系统/算子 | 严重级别 | 恢复要求 |
|---|---|---|---|---|
| 补丁容量不足 | 已满的单驱动缓冲继续追加 | Layer-D / Buffer | P1 (High) | `PushPatch` 返回 false，驱动报告 `ERR_DRIVER_OUTPUT_CAPACITY` 并中止不完整候选，按调整后的输入重新生成。 |
| 目标句柄无效 | 补丁目标代际过期或索引越界 | Layer-K / OCC Ingest | P1 (High) | 交付具体句柄错误，本次候选按声明的原子采用范围失败，保存有效边界。 |
| 输入防写违规 | 执行适配检测到输入防写违规 | Layer-D / 执行宿主 | P0 (Critical) | 依据已验证的页面、进程或运行器边界隔离影响，核对原任务、状态和恢复资格。 |
| 能力缺失 | 指定 CapabilityId 缺少可用驱动 | Layer-D / Router | P1 (High) | 原生 `ExecuteStep` 返回 `ERR_ROUTER_CAPABILITY_NOT_FOUND`，使用满足语义条件的已配置备选，或按运行政策等待。 |
| 执行超时 | 本参考配置的 `Step()` 耗时 $> 5.0\text{ms}$ | Layer-D / Scheduler | P1 (High) | 记录执行阶段，按实际取消及终止能力处理，节奏调整核对时间、误差及保留条件。 |

---

## 6. 测试用例与环境 (Conformance Test Fixtures)

### 6.1 真实只读切片防写与硬件内存保护测试夹具 (Test Fixture: ReadOnly Guard)

该夹具使用具备所需权限的 POSIX 故障子进程，固定页面映射及信号检查，分别报告页面防写、子进程退出和世界恢复检查。

- **测试方法**：
  1. 将 `ReadOnlyKernelSnapshot` 所引用的底层组件列内存通过 POSIX `mprotect(..., PROT_READ)` 设为硬件只读；
  2. 模拟非法 Driver 尝试强制转换 `const` 指针并写入数据；
- **断言门禁**：
  - 该用例写入只读页时触发 `SIGSEGV`，核对故障地址，并检查内核状态保持不变。

### 6.2 真实 10,000 实体补丁生成与 OCC 事务摄入压测夹具 (Test Fixture: 10k Patch Ingest Stress)
- **测试配置**：
  - 在真实 Dedicated Server 中，驱动模块单帧并发生成 10,000 条 `Transform` 位移补丁；
  - 提交至 `BufferedPatchSet` 并由 Layer-K 统一摄入 OCC 队列；
- **断言门禁**：
  1. 单帧生成并完成 10,000 条补丁摄入与代数应用总耗时严格 $\le 0.80\text{ms}$（单核耗时）；
  2. 内存常驻保持恒定，零动态堆内存扩展，AddressSanitizer 检出内存泄漏恒等于 $0\,\text{Bytes}$。

### 6.3 动态驱动在线热替换 (Hot Swap) 零停顿测试夹具 (Test Fixture: Hot Swap Conformance)
- **测试配置**：
  - 在 60Hz 持续迭代过程中，在线将基线 NavMesh 驱动热替换为增强版 NavMesh 驱动；
- **断言门禁**：
  - 替换发生帧执行耗时波动 $\le 0.05\text{ms}$（0 停顿）；
  - 全流程实体寻路状态无缝衔接，补丁流零丢失、零重复。

在途调用通过拥有型租约保持旧实例，最后租约释放后关闭及销毁。接口及生命周期见[原生驱动规格](../05_layer_d_driver_lld/01_DRIVER_ABI_SANDBOX_CONTEXT_LLD.md#32-原生租约与状态接续)，模型持久状态按对应迁移及采用流程接续，迟到输出核对当前资格。
