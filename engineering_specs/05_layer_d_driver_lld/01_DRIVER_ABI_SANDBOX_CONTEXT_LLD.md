# [WorldLoom-SPEC-LLD-D01] Layer-D DriverABI 统一沙箱与执行上下文详细设计说明书 (DriverABI Sandbox & Execution Context - Low-Level Design)

> **文档唯一编号**：`WorldLoom-SPEC-LLD-D01`  
> **文档修订**：`v1.2.0`  
> **WorldLoom 设计依据**：`docs/design/07-driver-algorithm-framework.md`, `docs/design/02-five-layer-architecture.md`, `docs/design/03-kernel-world-algebra.md`  
> **工程依赖**：`[Ref: WorldLoom-SPEC-REQ-001 §2 AXIOM-007]`, `[Ref: WorldLoom-SPEC-REQ-001 §3 FR-D01]`, `[Ref: WorldLoom-SPEC-REQ-005 §1]`, `[Ref: WorldLoom-SPEC-REQ-008 §2.1]`, `[Ref: WorldLoom-SPEC-ARCH-001 §1, §5]`, `[Ref: WorldLoom-SPEC-ICD-003 §1~§4]`  

---

## 1. DriverABI 沙箱执行架构与内存安全模型 (Driver Sandbox Architecture & Isolation Model)

本文定义原生组件与补丁流的驱动参考适配，模型共同契约由[07 号设计](../../docs/design/07-driver-algorithm-framework.md)拥有。原生接口、Wasm 执行环境及其他宿主适配分别声明可读范围、输出、资源和隔离机制，世界按实际能力选择绑定。

### 1.1 只读接口与执行隔离

Layer-D 的原生参考接口通过 `DriverExecutionContext` 提供只读输入，通过线程独占的 `BufferedPatchSet<16384>` 交付候选补丁。接口及生命周期的实际入口见 [driver_abi.hpp](../../src/driver/include/worldloom/driver/driver_abi.hpp)，输入视图和输出按完整任务的权限、依赖和采用条件解释。

进程内原生模块使用同进程的信任及故障边界。需要进程隔离、受控系统访问或可强制终止时，执行绑定选择具有相应能力的独立工作进程或受控运行器，并验证真实配置。页面保护按具体平台及内存映射检查，只读接口、页面防写、进程恢复和外部权限分别交付其范围，语义由[执行契约](../../docs/design/07-driver-algorithm-framework.md#10-执行环境与故障边界)拥有。

原生模块和 Wasm 适配分别声明布局、序列化、运行器和宿主导入。Wasm 执行接入核对实际引擎及指令、内存、等待和终止能力，当前内存及燃油辅助接口见[运行器规格](../08_mod_and_wasm_lld/01_WASM_SANDBOX_RUNTIME_ISOLATION_LLD.md)。

```
+---------------------------------------------------------------------------------------------------+
| [Layer-K 内核世界代数] (Sparse-Set ECS, FactStore, WorldRevision)                                 |
+------------------------------------+--------------------------------------------------------------+
                                     │ 导出不可变内存切片 ReadOnlyKernelSnapshot
                                     ▼
+---------------------------------------------------------------------------------------------------+
| [DriverABI 沙箱执行上下文] DriverExecutionContext (只读实体数组, 元胞微气候场, BVH 空间树)         |
+------------------------------------+--------------------------------------------------------------+
                                     │ 调用 Step(ctx, out_patches)
                                     ▼
+---------------------------------------------------------------------------------------------------+
| [Layer-D 算法模块实例] IDriverModule (Minkowski CCD / Wildfire PDE / NavMesh / Boids)             |
+------------------------------------+--------------------------------------------------------------+
                                     │ 输出候选补丁流 (SET / ADD / BIT_OR / BIT_AND)
                                     ▼
+---------------------------------------------------------------------------------------------------+
| [线程独占候选补丁缓冲区] BufferedPatchSet<16384> ──► 帧末提交 Layer-K OCC 事务队列统一仲裁         |
+---------------------------------------------------------------------------------------------------+
```

---

### 1.2 多模型组合与求值上下文

宿主将每次调用关联到完整任务，保存实例与分支、定义与制品、基础边界、组合角色、求值组、时间及单位映射、业务键和预算。紧凑执行上下文与完整记录共同解释，引用寿命覆盖实际计算及结果核对。

静态只读切片可用切片范围及版本保守记录依赖，动态查询同时记录成员范围、存在或缺失条件及相应版本。输出补丁引用实际候选与中间依赖，多个驱动按已声明组合或联合求解条件形成结果，之后再执行世界约束及采用检查。

联合求解和相容替代的输入、终止及恢复要求见[模型协作契约](../../docs/design/07-driver-algorithm-framework.md#5-模型组合与依赖)。固定缓冲容量耗尽、模型故障或未收敛分别返回实际阶段和最后有效边界，来源与恢复记录按[诊断契约](../../docs/design/16-observability-benchmark-security.md)交付。

## 2. `DriverExecutionContext` 详细内存布局与只读视图 API (Execution Context Memory Layout)

### 2.1 上下文结构体定义 (DriverExecutionContext: 128 Bytes)

```cpp
#pragma pack(push, 1)
struct alignas(64) DriverExecutionContext {
    uint64_t                 current_world_rev;        // 当前世界版本时钟 (8B)
    float                    delta_time;               // 模拟步长 Δt，单位为秒 (4B)
    uint32_t                 active_entities_count;    // 活跃实体总数 (4B)
    std::span<const EntityHandle> dense_handles;       // 稠密实体句柄切片 (16B)
    std::span<const uint8_t> transform_slice;          // TransformPOD 组件列切片 (16B)
    std::span<const uint8_t> velocity_slice;           // VelocityPOD 组件列切片 (16B)
    const void*              cellular_field_read_ptr;  // 元胞场只读缓冲区指针 (8B)
    const void*              spatial_bvh_read_ptr;     // 空间 BVH 树只读根指针 (8B)
    const void*              custom_driver_config_ptr; // 自定义配置数据块只读指针 (8B)
    uint64_t                 execution_tick;           // 当前执行的世界 Tick (8B)
    uint8_t                  reserved_padding[32];     // 严格填充补齐至 128 字节 (32B)
};
#pragma pack(pop)
static_assert(sizeof(DriverExecutionContext) == 128, "DriverExecutionContext must be exactly 128 bytes");
static_assert(alignof(DriverExecutionContext) == 64, "DriverExecutionContext must have 64-byte alignment");
```

### 2.2 类型安全只读组件提取 API (Type-Safe Component Read API)

```cpp
template <typename TComponent>
[[nodiscard]] inline const TComponent* ReadComponentFromContext(
    const DriverExecutionContext& ctx,
    uint32_t dense_idx
) noexcept {
    static_assert(std::is_trivially_copyable_v<TComponent>, "Component must be POD");
    if (dense_idx >= ctx.active_entities_count) [[unlikely]] {
        return nullptr;
    }
    if (dense_idx >= ctx.transform_slice.size() / sizeof(TComponent) ||
        reinterpret_cast<std::uintptr_t>(ctx.transform_slice.data()) % alignof(TComponent) != 0) {
        return nullptr;
    }
    const auto* data_ptr = reinterpret_cast<const TComponent*>(ctx.transform_slice.data());
    return &data_ptr[dense_idx];
}
```

---

## 3. 在线热替换与调用生命周期

### 3.1 驱动生命周期有限状态机 (Driver Lifecycle FSM)

```
[ 0. 模块加载就绪 (UNLOADED) ] ──► [ 1. 初始化校验 (INITIALIZING) ] ──► [ 2. 活跃执行 (ACTIVE_RUNNING) ]
                                                                                   │
                                                                                   ├─► [ 3. 热替换排空 (HOT_SWAP_DRAINING) ]
                                                                                   │         │ (原子切换指针至新实例)
                                                                                   │         ▼
                                                                                   └─► [ 4. 资源释放注销 (TERMINATED) ]
```

### 3.2 原生租约与状态接续

| 入口 | 实际调用与所有权 |
|---|---|
| `RegisterOrHotSwap(new_driver, init_params)` | 初始化新驱动并准备拥有型控制块，成功后交换活动实例，失败返回 false 并保留旧入口 |
| `AcquireActiveDriver()` | 取得 `shared_ptr<IDriverModule>` 租约，寿命覆盖调用及所借用的驱动状态 |
| `ExecuteStep(ctx, out_patches)` | 持有活动租约执行 Step，能力缺失返回 `ERR_ROUTER_CAPABILITY_NOT_FOUND` |
| `GetActiveDriver()` | 顺序调用的兼容借用，使用期截止到下一次替换或关闭 |
| `Shutdown()` | 解除活动入口，旧驱动在最后租约释放时调用 Shutdown 并销毁 |

每个驱动由单一仿真调用方推进，替换及关闭可与持有租约的在途调用并发。新驱动初始化和所有权准备在交换前完成，旧调用结果继续关联原模型、输入和采用资格。运行学习或其他持久模型状态通过确切迁移计划准备并核对，入口交换、状态转换及世界采用各自保留结果，依据见[学习状态契约](../../docs/design/07-driver-algorithm-framework.md#9-运行中的学习与自适应)。

---

## 4. 补丁溢出防护与输出缓冲区管理 (PatchSet Buffer Overflow Protection)

- **容量拒绝与候选完整性**：
  当单驱动模块单帧产生的原子补丁数量达到 `BufferedPatchSet` 的 16,384 容量上限时：
  1. `PushPatch` 拒绝继续追加并返回 `false`，调用方报告补丁容量错误；
  2. 已缓冲补丁保持不变，调用方中止不完整候选，不采用其中的部分效果；
  3. 调整输入或预算后重新生成完整候选。物理碰撞、燃烧伤害等规则效果按候选整体处理。

---

## 5. 错误矩阵、安全断言与边界守卫 (Error Matrix & Safety Bounds)

| 接入诊断类别 | 触发判定条件 | 发生子系统/算子 | 严重级别 | 恢复要求 |
|---|---|---|---|---|
| 驱动异常或进程故障 | 运行适配报告驱动异常或进程故障 | Layer-D / 执行宿主 | P0 (Critical) | 按实际故障范围核对原任务和保存边界，具备隔离及接管能力时恢复对应工作，备选另核对语义条件。 |
| 执行超时 | 本参考配置的 `Step()` 耗时超过 $5.0\text{ms}$ 预算 | Layer-D / Scheduler | P1 (High) | 记录实际阶段，按运行器的取消和终止能力处理，节奏或步长调整核对时间、误差、依赖及保留查询。 |
| 输入防写违规 | 所选运行适配检测到输入防写违规 | Layer-D / 执行宿主 | P0 (Critical) | 按已验证的页面、进程或运行器边界隔离影响，恢复先核对状态及来源。 |
| 补丁容量不足 | 16,384 条缓冲已满后继续追加 | Layer-D / OutputBuffer | P1 (High) | `PushPatch` 返回 false，调用方中止不完整候选，调整输入或预算后重新生成。 |

原生接口的具体返回值由对应调用交付，能力缺失为 `ERR_ROUTER_CAPABILITY_NOT_FOUND`，驱动输出容量错误使用 `ERR_DRIVER_OUTPUT_CAPACITY`。执行宿主的异常及超时诊断按所选运行器的模式编码，记录原结果及对应恢复阶段。

---

## 6. 测试用例与环境 (Conformance Test Fixtures)

### 6.1 真实只读切片硬件内存保护测试夹具 (Test Fixture: Hardware Memory Protection)

该夹具固定 POSIX 平台，使用独立故障子进程和实际页面保护，分别核对页面防写及父进程恢复范围。

- **测试配置**：
  1. 将 `DriverExecutionContext` 引用的底层组件内存通过 POSIX `mprotect(..., PROT_READ)` 设为只读；
  2. 驱动模块尝试通过指针强转写入数据；
- **断言门禁**：
  - 该用例写入只读页时触发 `SIGSEGV`，核对故障地址，并检查内核状态保持不变。

### 6.2 在线热替换租约与状态接续夹具
- **测试配置**：
  - 在 60Hz 连续物理仿真循环中，在线将基线物理驱动热替换为增强版物理驱动；
- **断言门禁**：
  1. 替换发生帧的指针切换耗时严格 $\le 0.05\,\text{ms}$；
  2. 60Hz 连续物理模拟零丢帧、零死锁，补丁流连续输出无断裂。
   3. 旧调用持有租约期间实例存活，最后租约释放后关闭一次，后续调用取得新实例。
   4. 使用持久状态的驱动按迁移计划接续，初始化失败、源状态变化和迟到结果分别核对其实际阶段。

### 6.3 2,000 实体全量驱动管线并发压测门禁 (Test Fixture: 2000 Entity Driver Stress)
- **测试配置**：
  - 驱动管线全量处理 2,000 个实体的物理运动、碰撞检测与元胞场更新；
- **断言门禁**：
  1. 单帧驱动 `Step()` 执行与 10,000 条补丁生成总耗时严格 $\le 0.80\,\text{ms}$（单核耗时）；
  2. 物理内存常驻稳定在 $\le 16.0\text{MB}$，零动态堆内存扩展，AddressSanitizer 检出内存泄漏恒等于 $0\,\text{Bytes}$。
