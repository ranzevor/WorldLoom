# [WorldLoom-SPEC-LLD-M04] Layer-M WebAssembly Host 导入导出接口与数据封送详细设计说明书 (Wasm Host Import/Export Bindings & Data Marshalling - Low-Level Design)

> **文档唯一编号**：`WorldLoom-SPEC-LLD-M04`  
> **文档修订**：`v1.1.0`  
> **WorldLoom 设计依据**：`docs/design/12-mod-plugin-world-package.md`, `docs/design/07-driver-algorithm-framework.md`, `docs/design/02-five-layer-architecture.md`, `docs/design/03-kernel-world-algebra.md`  
> **工程依赖**：`[Ref: WorldLoom-SPEC-REQ-001 §3 FR-M03]`, `[Ref: WorldLoom-SPEC-REQ-002 §3.1]`, `[Ref: WorldLoom-SPEC-REQ-008 §1.1, §2.1]`, `[Ref: WorldLoom-SPEC-ARCH-001 §1, §5]`, `[Ref: WorldLoom-SPEC-ICD-003 §1~§4]`, `[Ref: WorldLoom-SPEC-LLD-D01 §1~§3]`, `[Ref: WorldLoom-SPEC-LLD-M01 §1~§4]`  

---

## 1. Host-Guest 跨边界 FFI 接口代数模型与数据封送 (Host-Guest FFI & Canonical ABI Formalism)

### 1.1 数据封送映射与零指针泄露不变式 (Zero-Host-Pointer Leakage Invariant)
本参考绑定使用 `i32`、`i64`、`f32`、`f64` 传递参数，实体句柄、向量、结构体和字符串通过相应类型及线性内存范围封送。

- **代数句柄映射**：64 位 `EntityHandle` 映射为 Wasm 原生 `i64`（或拆分为 `i32_index, i32_gen` 双标量）；
- **内存切片指针映射**：结构体传递采用 `(i32_offset, i32_len)` 线性内存偏移元组；
- **零裸指针泄露公理**：宿主物理虚拟内存地址严禁直接暴露给 Wasm 沙箱，宿主通过线性内存基址与边界检查完成受控映射：
  $$Ptr_{\text{host}} = Base_{\text{linear\_memory}} + Offset_{\text{wasm}} \quad \left( \text{前提: } Offset_{\text{wasm}} + Len \le Size_{\text{linear\_memory}} \right)$$

```
[ 宿主进程 (Host Native C++20) ]                                 [ Wasm 沙箱 (Guest Plugin) ]
             │                                                                │
             ├─► worldloom_host_entity_get_transform(handle: i64, out_ptr: i32) ───┤ (传入 Wasm 内存偏移)
             │   1. 校验 out_ptr + 12 <= WasmLinearMemorySize                 │
             │   2. 从 Layer-K 只读快照提取 Transform 数据                    │
             │   3. 直接向 (WasmBase + out_ptr) 拷贝 12 字节 ───────────────►│ (直接读取本地结构体)
             │                                                                │
             ├─► worldloom_host_emit_patch(handle, comp_id, offset, op, val) ◄──────┤ (发射状态变更指令)
             │   1. 校验实体代际有效性                                         │
             │   2. 封装为 24B AtomicComponentPatch 注入 BufferedPatchSet      │
```

---

## 2. 核心 Host 导入导出 API 规范 (Core Host Import/Export APIs)

### 2.1 宿主导出给 Wasm 沙箱的核心 API 清单 (Host Imports)

```cpp
extern "C" {

// 1. 实体空间与组件读取 (只读安全访问)
[[nodiscard]] int32_t worldloom_host_entity_get_transform(
    int64_t  entity_handle,
    uint32_t out_wasm_offset
) noexcept;

[[nodiscard]] int32_t worldloom_host_entity_get_component(
    int64_t  entity_handle,
    uint32_t component_type_id,
    uint32_t out_wasm_offset,
    uint32_t max_bytes
) noexcept;

// 2. 空间范围近邻实体查询 (以圆形区域检索实体句柄)
[[nodiscard]] int32_t worldloom_host_query_spatial_entities(
    float    center_x,
    float    center_y,
    float    radius,
    uint32_t out_handles_wasm_offset,
    uint32_t max_count
) noexcept;

// 3. 状态变更补丁发射 (原子状态写入)
[[nodiscard]] int32_t worldloom_host_emit_patch(
    int64_t  target_handle,
    uint16_t component_type_id,
    uint16_t field_offset,
    uint8_t  op_code,
    uint64_t payload_val_u64
) noexcept;

// 4. 世界环境与时钟查询
[[nodiscard]] int64_t worldloom_host_get_world_tick() noexcept;

// 5. 结构化日志输出
void worldloom_host_log(
    uint32_t log_level,
    uint32_t msg_wasm_offset,
    uint32_t msg_len
) noexcept;

}
```

世界时钟查询与其他 Host Call 共用沙箱运行状态和燃油检查。暂停或禁用的沙箱拒绝调用；`WasmFFIBindingManager::HostGetWorldTick` 在拒绝或燃油耗尽时返回 `-1`，并报告实际触发 Trap 的错误。燃油耗尽对应 `ERR_WASM_FUEL_EXHAUSTED`，内存越界对应 `ERR_WASM_MEMORY_ACCESS_VIOLATION`。

调用者通过 `last_error_code` 判断结果：`0` 表示成功，返回值保留 `u64` 时刻的完整 64 位模式；非零表示失败。成功返回 `UINT64_MAX` 时，`i64` 返回值为 `-1`，错误码仍为 `0`。成功调用记录调用次数并清除上次错误。

`fuel_consumed_in_ffi` 累计实际燃油消耗，包括失败调用耗掉的剩余预算；暂停或禁用状态的拒绝不消耗燃油。

宿主按[执行配置](../../docs/design/07-driver-algorithm-framework.md#10-执行环境与故障边界)绑定实际可读快照、允许导入、文件及网络和工具范围。初始化、运行、保存和迁移各阶段分别核对权限，外部实际操作通过对应连接及稳定操作身份处理。宿主调用的等待、资源上界及取消由执行适配声明，指令燃油、实际运行时间和外部资源分别计量。

模型学习或自适应状态按其[运行契约](../../docs/design/07-driver-algorithm-framework.md#9-运行中的学习与自适应)声明来源、修订、输出和保存边界。内存写入、候选生成、状态更新及世界采用分别核对实际完成阶段，恢复读取已保存状态及原操作。

### 2.2 Wasm Mod 插件必须导出的生命周期钩子 (Guest Exports)
- `worldloom_mod_init(uint32_t mod_id) -> int32_t`：插件初始化钩子；
- `worldloom_mod_on_tick(uint64_t current_tick, float dt)`：60Hz 物理主循环钩子；
- `worldloom_mod_on_event(uint32_t event_type, uint32_t event_data_offset, uint32_t len)`：事件监听回调；
- `worldloom_mod_shutdown()`：插件卸载资源释放。

---

## 3. 紧凑数据结构与内存排布 (FFI Memory Layout)

### 3.1 FFI 绑定执行上下文结构体 (WasmFFIContextPOD: 64 Bytes)

```cpp
#pragma pack(push, 1)
struct alignas(64) WasmFFIContextPOD {
    uint32_t mod_id;                     // 所属 Mod 唯一 ID (4B)
    uint32_t active_patches_emitted;     // 当帧已发射的补丁计数器 (4B)
    uint64_t fuel_consumed_in_ffi;       // FFI 跨层调用消耗燃油总数 (8B)
    uint64_t linear_memory_base_ptr;     // 宿主映射的线性内存物理基址 (8B)
    uint32_t linear_memory_size_bytes;   // 当前分配的线性内存容量 (4B)
    uint32_t last_error_code;            // 上一次 FFI 错误码 (4B)
    std::array<uint32_t, 4> host_call_counts; // Transform、时钟、范围查询、补丁成功调用次数 (16B)
    uint8_t  reserved_padding[16];       // 严格填充补齐至 64 字节 (16B)
};
#pragma pack(pop)
static_assert(sizeof(WasmFFIContextPOD) == 64, "WasmFFIContextPOD must be exactly 64 bytes");
static_assert(alignof(WasmFFIContextPOD) == 64, "WasmFFIContextPOD must have 64-byte alignment");
```

---

## 4. 跨边界内存安全校验与补丁封送算法实现 (FFI Implementation)

```cpp
class WasmFFIBindingManager {
public:
    explicit WasmFFIBindingManager(WasmFFIContextPOD& ctx, BufferedPatchSet<16384>& patch_set) noexcept
        : ctx_(ctx), patch_set_(patch_set) {}

    // 安全检查 Wasm 内存指针与长度是否在合法线性内存区间内
    [[nodiscard]] inline bool ValidateWasmRange(uint32_t offset, uint32_t len) const noexcept {
        return (static_cast<uint64_t>(offset) + static_cast<uint64_t>(len)) <= ctx_.linear_memory_size_bytes;
    }

    // 实体 Transform 读取算子 (单次耗时 <= 15ns)
    [[nodiscard]] int32_t HostGetTransform(
        int64_t handle_val,
        uint32_t out_wasm_offset,
        const ReadOnlyKernelSnapshot& k_snap
    ) noexcept {
        if (!ValidateWasmRange(out_wasm_offset, 12)) {
            ctx_.last_error_code = 1; // 内存越界
            return -1;
        }

        EntityHandle handle{ .raw_value = static_cast<uint64_t>(handle_val) };
        const auto* trans = k_snap.GetTransform(handle);
        if (trans == nullptr) {
            ctx_.last_error_code = 2; // 实体不存在或已废弃
            return -2;
        }

        uint8_t* dst = reinterpret_cast<uint8_t*>(ctx_.linear_memory_base_ptr) + out_wasm_offset;
        std::memcpy(dst, trans, 12); // 拷贝 X, Y, Z
        ctx_.host_call_counts[0]++;
        return 0; // 成功
    }

    // 原子补丁注入算子 (单次耗时 <= 10ns)
    [[nodiscard]] int32_t HostEmitPatch(
        int64_t handle_val,
        uint16_t comp_id,
        uint16_t offset,
        uint8_t op,
        uint64_t val
    ) noexcept {
        EntityHandle handle{ .raw_value = static_cast<uint64_t>(handle_val) };
        
        AtomicComponentPatch patch{
            .target_entity_idx = handle.index,
            .target_entity_gen = handle.generation,
            .component_type_id = comp_id,
            .field_offset = offset,
            .op_code = static_cast<PatchOpCode>(op),
            .data_type = PatchDataType::TYPE_U64,
            .reserved_flags = 0,
            .payload_value = { .val_u64 = val }
        };

        if (!patch_set_.PushPatch(patch)) {
            ctx_.last_error_code = 3; // 缓冲区溢出
            return -3;
        }

        ctx_.active_patches_emitted++;
        ctx_.host_call_counts[3]++;
        return 0; // 成功
    }

private:
    WasmFFIContextPOD& ctx_;
    BufferedPatchSet<16384>& patch_set_;
};
```

---

## 5. 错误矩阵、安全断言与边界守卫 (Error Matrix & Safety Bounds)

| 错误代码 (Spec 28) | 触发判定条件 | 发生子系统/算子 | 严重级别 | 系统降级与自愈策略 |
|---|---|---|---|---|
| `ERR_WASM_FFI_POINTER_OUT_OF_BOUNDS` | 传入的 Wasm 偏移超出现有线性内存边界 | Layer-M / FFI | P1 (High) | 立即拒绝数据传输，返回 -1 错误码，记录异常。 |
| `ERR_WASM_FFI_ENTITY_EXPIRED` | 目标句柄的代际与内核当前活跃代际不匹配 | Layer-M / FFI | P2 (Medium) | 拦截对已死亡实体的操作，返回 -2 错误码。 |
| `ERR_WASM_FFI_PATCH_BUFFER_FULL` | 单帧发射补丁数超过 16,384 容量限制 | Layer-M / PatchBuffer | P1 (High) | 拒绝当前补丁并返回容量错误；已缓冲补丁保持不变，由调用方中止候选或调整预算后重新生成。 |

---

## 6. 测试用例与环境 (Conformance Test Fixtures)

### 6.1 Transform 双向数据读取与补丁发射测试夹具 (Test Fixture: FFI Data Flow Invariant)
- **测试配置**：
  - 构造实体 `#100`（位置 $X = 10.0, Y = 20.0, Z = 0.0$）；
  - Wasm 沙箱调用 `worldloom_host_entity_get_transform` 读取，计算后调用 `worldloom_host_emit_patch` 发射增量；
- **断言门禁**：
  1. Wasm 内存中精准读取到 $10.0, 20.0, 0.0$；
  2. 宿主 `BufferedPatchSet` 成功捕获到对应的 `ADD_SCALAR` 补丁；
  3. 单次 FFI 往返耗时严格 $\le 25.0\,\text{ns}$。

### 6.2 非法越界指针注入安全防御夹具 (Test Fixture: FFI Boundary Violation Guard)
- **测试配置**：
  - 沙箱试图读取 `out_wasm_offset = 0x02000000`（32MB，超出 16MB 限制）；
- **断言门禁**：
  1. FFI 算子严格返回错误码 `-1`，拦截非法内存读写；
  2. 宿主物理内存零污染，沙箱未触发不可控段错误崩溃。

### 6.3 100 个 Wasm Mod 并发 FFI 调用压测门禁 (Test Fixture: 100 Mods FFI Stress)
- **测试配置**：
  - 100 个活跃 Wasm 沙箱单帧并发执行 10,000 次 FFI 读取与补丁发射；
- **断言门禁**：
  1. 10,000 次 FFI 调用全量调度与数据封送总耗时严格 $\le 0.45\,\text{ms}$（单核耗时）；
  2. 物理内存常驻稳定在 $\le 8.0\text{MB}$，AddressSanitizer 检出内存泄漏恒等于 $0\,\text{Bytes}$。
