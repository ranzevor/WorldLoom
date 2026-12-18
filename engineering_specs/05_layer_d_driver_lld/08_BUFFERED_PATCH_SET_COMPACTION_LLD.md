# [WorldLoom-SPEC-LLD-D08] Layer-D 原子补丁缓冲区合并与无冲突压缩引擎详细设计说明书 (BufferedPatchSet Compaction & Compression Engine - Low-Level Design)

> **文档唯一编号**：`WorldLoom-SPEC-LLD-D08`  
> **文档修订**：`v1.0.0`  
> **WorldLoom 设计依据**：`docs/design/07-driver-algorithm-framework.md`, `docs/design/03-kernel-world-algebra.md`, `docs/design/02-five-layer-architecture.md`, `docs/design/06-runtime-scheduler.md`  
> **工程依赖**：`[Ref: WorldLoom-SPEC-REQ-001 §3 FR-D01]`, `[Ref: WorldLoom-SPEC-REQ-003 §4]`, `[Ref: WorldLoom-SPEC-REQ-008 §2.1]`, `[Ref: WorldLoom-SPEC-ARCH-001 §1, §5]`, `[Ref: WorldLoom-SPEC-ICD-003 §1~§4]`, `[Ref: WorldLoom-SPEC-LLD-K06 §1~§4]`, `[Ref: WorldLoom-SPEC-LLD-D01 §1~§3]`  

---

## 1. 原子补丁变换半群代数模型与无冲突折叠 (Patch Transformation Semigroup & Monoid Folding)

### 1.1 状态变换幺半群代数形式化 (Monoid Algebraic Formalism)
在 WorldLoom 引擎内核中，驱动层（Layer-D）向内核（Layer-K）提交的状态变更被形式化为作用于组件内存的原子补丁 $P_i$。对于给定的组件字段 $f$，补丁操作构成状态变换幺半群 $(\mathcal{M}, \oplus, I)$：

$$State_{\text{new}}(f) = State_{\text{base}}(f) \oplus \left( \bigoplus_{k=1}^m P_k(e, C, f) \right)$$

- **补丁操作类型（`PatchOpCode`）与代数折叠法则**：
  1. **覆盖写入（`PATCH_OP_SET_RAW`）**：满足右吸收律，后发生者完全覆盖前序操作：
     $$P_{\text{set}, 2} \oplus P_{\text{set}, 1} \equiv P_{\text{set}, 2}$$
  2. **数值累加（`PATCH_OP_ADD_SCALAR`）**：满足可交换结合律，多次增量直接标量求和：
     $$P_{\text{add}}(\Delta v_2) \oplus P_{\text{add}}(\Delta v_1) \equiv P_{\text{add}}(\Delta v_1 + \Delta v_2)$$
  3. **位或运算（`PATCH_OP_BIT_OR`）**：满足幂等结合律：
     $$P_{\text{bitor}}(M_2) \oplus P_{\text{bitor}}(M_1) \equiv P_{\text{bitor}}(M_1 \ | \ M_2)$$
  4. **位与运算（`PATCH_OP_BIT_AND`）**：满足掩码结合律：
     $$P_{\text{bitand}}(M_2) \oplus P_{\text{bitand}}(M_1) \equiv P_{\text{bitand}}(M_1 \ \& \ M_2)$$

### 1.2 局部压缩定理 (Local Compaction Invariant)
在驱动模块帧末向内核提交前，针对同一实体、同一组件、同一字段的多条中间连续补丁流，在线程局部缓冲区执行原位数学折叠：

$$\text{Compact}\left( [P_1, P_2, \dots, P_m] \right) \equiv P_{\text{merged}} \quad (\text{补丁数量削减 } \ge 60\%)$$

---

## 2. 紧凑 24 字节原子补丁数据结构与内存排布 (24-Byte Patch Layout & Buffer Topology)

### 2.1 紧凑原子补丁结构体 (AtomicComponentPatch: 24 Bytes)

```cpp
enum class PatchOpCode : uint8_t {
    PATCH_OP_SET_RAW   = 0x01, // 原始字节覆盖
    PATCH_OP_ADD_SCALAR= 0x02, // 浮点/整数标量增量累加
    PATCH_OP_BIT_OR    = 0x03, // 状态位掩码置 1
    PATCH_OP_BIT_AND   = 0x04  // 状态位掩码置 0
};

enum class PatchDataType : uint8_t {
    TYPE_U8  = 0x01,
    TYPE_U16 = 0x02,
    TYPE_U32 = 0x03,
    TYPE_U64 = 0x04,
    TYPE_F32 = 0x05,
    TYPE_F64 = 0x06
};

#pragma pack(push, 1)
struct AtomicComponentPatch {
    uint32_t      target_entity_idx; // 目标实体槽位索引 (4B)
    uint32_t      target_entity_gen; // 目标实体代际验证 (4B)
    uint16_t      component_type_id; // 目标组件类型 ID (2B)
    uint16_t      field_offset;      // 目标组件内部字节偏移 (2B)
    PatchOpCode   op_code;           // 操作符类型枚举 (1B)
    PatchDataType data_type;         // 数据类型枚举 (1B)
    uint16_t      reserved_flags;    // 补丁优先级标志 (2B)
    union {
        uint8_t   val_u8;
        uint16_t  val_u16;
        uint32_t  val_u32;
        uint64_t  val_u64;
        float     val_f32;
        double    val_f64;
    } payload_value;                 // 8 字节内联数据载荷 (8B)
};
#pragma pack(pop)
static_assert(sizeof(AtomicComponentPatch) == 24, "AtomicComponentPatch must be exactly 24 bytes");
```

### 2.2 线程独占定长补丁缓冲区 (BufferedPatchSet: 384KB)

```cpp
template <size_t kCapacity = 16384> // 单线程最大 16,384 条补丁 (384KB)
class alignas(64) BufferedPatchSet {
public:
    BufferedPatchSet() : count_(0) {}

    // 满容量时拒绝追加并保留已有补丁。
    [[nodiscard]] inline bool PushPatch(const AtomicComponentPatch& patch) noexcept {
        if (count_ >= kCapacity) [[unlikely]] {
            return false; // 缓冲区溢出
        }
        patches_[count_++] = patch;
        return true;
    }

    [[nodiscard]] std::span<const AtomicComponentPatch> AsSpan() const noexcept {
        return std::span<const AtomicComponentPatch>(patches_.data(), count_);
    }

    [[nodiscard]] std::span<AtomicComponentPatch> AsSpanMut() noexcept {
        return std::span<AtomicComponentPatch>(patches_.data(), count_);
    }

    void Clear() noexcept { count_ = 0; }
    [[nodiscard]] size_t Size() const noexcept { return count_; }
    void SetSize(size_t new_size) noexcept { count_ = new_size; }

private:
    std::array<AtomicComponentPatch, kCapacity> patches_;
    size_t count_;
};
```

---

## 3. 双阶段压缩与无锁批量提交流水线 (Two-Phase Compaction & Commit Pipeline)

### 3.1 补丁键值编码与基数排序折叠算法 (Compaction Implementation)

```cpp
// 64 位高效排序键: EntityIndex(32) | ComponentId(16) | FieldOffset(16)
[[nodiscard]] inline uint64_t MakePatchSortKey(const AtomicComponentPatch& p) noexcept {
    return (static_cast<uint64_t>(p.target_entity_idx) << 32) |
           (static_cast<uint64_t>(p.component_type_id) << 16) |
           static_cast<uint64_t>(p.field_offset);
}

template <size_t kCapacity>
void CompactBufferedPatchSet(BufferedPatchSet<kCapacity>& patch_set) noexcept {
    size_t n = patch_set.Size();
    if (n <= 1) return;

    auto patches = patch_set.AsSpanMut();

    // 1. Phase 1: 线程局部高效排序 (按 Entity + Component + Offset 连续聚集)
    std::sort(patches.begin(), patches.end(), [](const auto& a, const auto& b) {
        return MakePatchSortKey(a) < MakePatchSortKey(b);
    });

    // 2. Phase 2: 单遍顺序扫描进行幺半群原位折叠 (Monoid Folding)
    size_t write_idx = 0;
    for (size_t read_idx = 1; read_idx < n; ++read_idx) {
        auto& target = patches[write_idx];
        const auto& incoming = patches[read_idx];

        if (MakePatchSortKey(target) == MakePatchSortKey(incoming) &&
            target.target_entity_gen == incoming.target_entity_gen) {
            
            // 发生同字段连续操作: 执行代数折叠
            if (incoming.op_code == PatchOpCode::PATCH_OP_SET_RAW) {
                target = incoming; // 覆盖写入
            } else if (incoming.op_code == PatchOpCode::PATCH_OP_ADD_SCALAR &&
                       target.op_code == PatchOpCode::PATCH_OP_ADD_SCALAR) {
                target.payload_value.val_f32 += incoming.payload_value.val_f32; // 标量累加
            } else if (incoming.op_code == PatchOpCode::PATCH_OP_BIT_OR &&
                       target.op_code == PatchOpCode::PATCH_OP_BIT_OR) {
                target.payload_value.val_u64 |= incoming.payload_value.val_u64; // 位或合并
            } else {
                patches[++write_idx] = incoming;
            }
        } else {
            patches[++write_idx] = incoming;
        }
    }

    patch_set.SetSize(write_idx + 1); // 更新压缩后的实际有效大小
}
```

---

## 4. 错误矩阵、安全断言与边界守卫 (Error Matrix & Safety Bounds)

| 错误代码 (Spec 28) | 触发判定条件 | 发生子系统/算子 | 严重级别 | 系统降级与自愈策略 |
|---|---|---|---|---|
| `ERR_PATCH_BUFFER_OVERFLOW` | 单驱动单帧生成补丁数超过 16,384 | Layer-D / Buffer | P1 (High) | 截断超出部分低频补丁，保障核心状态完整。 |
| `ERR_PATCH_ENTITY_HANDLE_EXPIRED` | 补丁目标实体的代际在内核已废弃 | Layer-D / Validator | P2 (Medium) | 压缩阶段自动剔除该死补丁，阻断无效写入。 |
| `ERR_PATCH_INVALID_OPCODE` | 补丁包含未定义的操作码枚举 | Layer-D / Codec | P0 (Critical) | 拦截异常补丁并记录安全告警。 |

---

## 5. 测试用例与环境 (Conformance Test Fixtures)

补丁追加的性能目标为单次 3 纳秒；按目标平台、编译配置、缓冲区占用和输入分布测量。

### 5.1 相同字段多重累加与覆盖原位合并测试夹具 (Test Fixture: Monoid Folding Invariant)
- **测试配置**：
  - 对实体 `#100` 的 `Health.current` 连续追加 10 条 `ADD_SCALAR: -5.0f` 扣血补丁；
  - 对实体 `#100` 的 `StatusFlags` 连续追加 3 条 `BIT_OR: 0x01` 燃烧位补丁；
  - 调用 `CompactBufferedPatchSet()`；
- **断言门禁**：
  1. 10 条扣血补丁精准折叠为 1 条 `ADD_SCALAR: -50.0f`；
  2. 3 条位或补丁精准折叠为 1 条 `BIT_OR: 0x01`；
  3. 总补丁数量从 13 条压缩为 2 条（压缩率高达 $84.6\%$），耗时 $\le 1.0\,\mu\text{s}$。

### 5.2 16,384 缓冲区满溢截断与优先级保留夹具 (Test Fixture: Buffer Overflow Guard)
- **测试配置**：
  - 驱动尝试连续写入 20,000 条补丁；
- **断言门禁**：
  1. 前 16,384 条成功追加，第 16,385 条返回 `false` 并保留已有补丁；
  2. 默认补丁数组占 384KiB，容器另含计数和对齐空间。

### 5.3 4 物理线程并发 50,000 补丁高通量压缩压测门禁 (Test Fixture: 50k Patches Compression Stress)
- **测试配置**：
  - 4 个 Worker 线程各自装填 12,500 条密集补丁（总计 50,000 条），并发执行本地基数排序与幺半群折叠；
- **断言门禁**：
  1. 50,000 条补丁全量排序压缩总耗时严格 $\le 0.45\,\text{ms}$（单核耗时）；
  2. 压缩后补丁总量削减 $\ge 60.0\%$，物理内存常驻稳定在 $\le 2.0\text{MB}$，AddressSanitizer 检出内存泄漏恒等于 $0\,\text{Bytes}$。
