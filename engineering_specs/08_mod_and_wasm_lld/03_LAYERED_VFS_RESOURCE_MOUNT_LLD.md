# [WorldLoom-SPEC-LLD-M03] Layer-M 分层虚拟文件系统 (Layered VFS) 与资源重载详细设计说明书 (Layered VFS & Resource Override - Low-Level Design)

> **文档唯一编号**：`WorldLoom-SPEC-LLD-M03`  
> **文档修订**：`v1.0.0`  
> **WorldLoom 设计依据**：`docs/design/12-mod-plugin-world-package.md`, `docs/design/04-world-class-evolution.md`, `docs/design/02-five-layer-architecture.md`  
> **工程依赖**：`[Ref: WorldLoom-SPEC-REQ-001 §3 FR-M02]`, `[Ref: WorldLoom-SPEC-REQ-002 §3.2]`, `[Ref: WorldLoom-SPEC-REQ-008 §1.1, §2.1]`, `[Ref: WorldLoom-SPEC-ARCH-001 §1, §5]`, `[Ref: WorldLoom-SPEC-LLD-M01 §1~§3]`, `[Ref: WorldLoom-SPEC-LLD-M02 §1~§4]`  

---

## 1. 分层虚拟文件系统 (Layered VFS) 挂载栈代数模型 (Layered Mount Stack Formalism)

### 1.1 资源覆盖解析形式化 (Resource Resolution Formalism)
在 WorldLoom 扩展与模组系统（Layer-M），虚拟文件系统对外暴露统一的虚拟命名空间（如 `vfs://assets/textures/player.png`），内部由一组具有优先级的挂载层栈 $\mathcal{M}_{\text{stack}} = [L_0, L_1, \dots, L_k]$ 构成：

$$\text{Resolve}(path, \mathcal{M}_{\text{stack}}) = \arg\max_{L_i \in \mathcal{M}_{\text{stack}}} \left\{ \text{Priority}(L_i) \mid \text{Exists}(path, L_i) \right\}$$

- **挂载层级拓扑定义**：
  - **Layer 0 (Core Engine)**：基础引擎不可变只读包（`Priority = 0`）；
  - **Layer 1 (Official World)**：官方标准世界资源包（`Priority = 100`）；
  - **Layer 2..K (Third-Party Mods)**：第三方 Mod 挂载层（`Priority = 200 + i \times 10`，严格依据 SemVer 拓扑排序层级赋值）；
  - **Top Layer (Dev Overlay)**：本地创作者调试与可写工作区（`Priority = 9999`）。

```
+───────────────────────────────────────────────────────────────────────────────────────────────────+
| 虚拟资源请求: vfs://entities/dragon.json                                                           |
+───────────────────────────────────────────────────────────────────────────────────────────────────+
       │
       ▼ 从栈顶向下依次探测存在性 (基于 64 位路径哈希 O(1) 检索)
+───────────────────────────────────────────────────────────────────────────────────────────────────+
| [ Layer 3: Mod "HD_Dragon" (Priority 220) ] ──► 匹配命中! (返回高精材质与属性)                   |
| ───────────────────────────────────────────────────────────────────────────────────────────────── |
| [ Layer 2: Mod "Magic_Pack" (Priority 210) ]──► (被遮蔽 Shadowed)                                 |
| [ Layer 1: Official Base (Priority 100) ]  ──► (被遮蔽 Shadowed)                                 |
| [ Layer 0: Core Engine (Priority 0) ]      ──► (被遮蔽 Shadowed)                                 |
+───────────────────────────────────────────────────────────────────────────────────────────────────+
```

---

## 2. 64 位路径哈希定位与热卸载平滑回退算法 (Path Hashing & Fallback Pipeline)

### 2.1 FNV-1a 64-Bit 路径哈希算子 (Path Hash Invariant)

$$\text{Hash}_{\text{FNV1a64}}(S) = \left( \dots \left( (\text{OffsetBasis} \oplus s_1) \cdot \text{Prime} \right) \dots \oplus s_n \right) \cdot \text{Prime}$$

其中 $\text{OffsetBasis} = \text{0xCBF29CE484222325}, \ \text{Prime} = \text{0x100000001B3}$。

### 2.2 4,096 槽位开放寻址路径缓存表与回退实现 (Fast Lookup Table)

```cpp
struct VfsFileHandlePOD {
    uint64_t path_hash;      // 路径 FNV-1a 64位哈希 (8B)
    uint16_t layer_id;       // 所属挂载层 ID (2B)
    uint8_t  compression;    // 压缩类型 (0: None, 1: Zstd, 2: LZ4) (1B)
    uint8_t  flags;          // 标志位 (1B)
    uint32_t byte_size;      // 解压后字节大小 (4B)
    uint64_t file_offset;    // 归档包内字节偏移 (8B)
    const uint8_t* mmap_ptr; // 物理 mmap 只读指针 (8B)
};

class LayeredVFSManager {
public:
    LayeredVFSManager() : active_layers_count_(0) {
        path_lut_.fill(VfsFileHandlePOD{});
    }

    // 极速 O(1) 虚拟路径解析 (单次耗时 <= 8ns)
    [[nodiscard]] const VfsFileHandlePOD* ResolveFile(uint64_t path_hash) const noexcept {
        size_t slot = path_hash & 4095u;
        for (size_t probe = 0; probe < 16; ++probe) {
            size_t idx = (slot + probe) & 4095u;
            if (path_lut_[idx].path_hash == path_hash) {
                return &path_lut_[idx];
            }
            if (path_lut_[idx].path_hash == 0) break;
        }
        return nullptr; // 文件不存在
    }

    // 动态卸载 Mod 时的 O(N) 自动降级回退算子
    void UnloadModLayer(uint16_t layer_id) noexcept {
        for (size_t i = 0; i < 4096; ++i) {
            if (path_lut_[i].layer_id == layer_id) {
                uint64_t hash = path_lut_[i].path_hash;
                // 从剩余挂载层中寻找次高优先级替代者
                VfsFileHandlePOD fallback_handle{};
                bool found = FindFallbackInLowerLayers(hash, layer_id, fallback_handle);
                if (found) {
                    path_lut_[i] = fallback_handle; // 平滑无缝回退
                } else {
                    path_lut_[i] = VfsFileHandlePOD{}; // 清空条目
                }
            }
        }
    }

private:
    std::array<VfsFileHandlePOD, 4096> path_lut_;
    size_t active_layers_count_;

    bool FindFallbackInLowerLayers(uint64_t hash, uint16_t exclude_layer, VfsFileHandlePOD& out_h) const noexcept;
};
```

---

## 3. 紧凑数据结构与内存排布 (VFS Memory Layout)

### 3.1 挂载层与文件条目结构体 (64-Byte POD Layout)

```cpp
#pragma pack(push, 1)
struct alignas(64) VfsMountLayerPOD {
    uint16_t layer_id;                   // 挂载层唯一标识 (2B)
    uint16_t priority;                   // 覆盖优先级 [0, 9999] (2B)
    uint16_t layer_flags;                // 标志位 (0x01: READ_ONLY, 0x02: ENCRYPTED) (2B)
    uint16_t reserved_padding;           // 对齐填充 (2B)
    uint64_t mount_point_hash;           // 挂载点根目录哈希 (8B)
    char     layer_name[32];             // 挂载层名称 (32B)
    uint32_t total_files_count;          // 该层包含的文件总数 (4B)
    uint8_t  reserved_bytes[12];         // 严格填充补齐至 64 字节 (12B)
};
static_assert(sizeof(VfsMountLayerPOD) == 64, "VfsMountLayerPOD must be 64 bytes");
static_assert(alignof(VfsMountLayerPOD) == 64, "VfsMountLayerPOD must have 64-byte alignment");

struct alignas(64) VfsFileEntryPOD {
    uint64_t path_hash;                  // 完整虚拟路径 FNV-1a 哈希 (8B)
    uint16_t owner_layer_id;             // 归属挂载层 ID (2B)
    uint8_t  compression_type;           // 压缩算法 (0: RAW, 1: ZSTD, 2: LZ4) (1B)
    uint8_t  access_flags;               // 访问标志 (1B)
    uint32_t uncompressed_size;          // 原始解压后字节数 (4B)
    uint32_t compressed_size;            // 归档物理存储字节数 (4B)
    uint64_t archive_byte_offset;        // 归档包文件内字节偏移 (8B)
    uint32_t crc32_checksum;             // 内容 CRC32 校验码 (4B)
    uint64_t mmap_base_pointer;          // 物理内存映射虚拟基址 (8B)
    uint8_t  reserved_padding[20];       // 严格填充补齐至 64 字节 (20B)
};
static_assert(sizeof(VfsFileEntryPOD) == 64, "VfsFileEntryPOD must be 64 bytes");
static_assert(alignof(VfsFileEntryPOD) == 64, "VfsFileEntryPOD must have 64-byte alignment");
#pragma pack(pop)
```

---

## 4. 零拷贝 MMap 与 LZ4/Zstd 流式解压流水线 (Zero-Copy MMap & Streaming Pipeline)

- **只读内存映射（Zero-Copy MMap）**：  
  所有未压缩资源（纹理、音频、二进制配置表）在 Mod 加载阶段调用 Linux `mmap(nullptr, len, PROT_READ, MAP_SHARED, fd, offset)` 直接映射进虚拟内存空间，运行时访问零拷贝、零系统调用开销。
- **解压缓冲池（Decompression Chunk Pool: 16.0MB）**：  
  预分配全局 16.0MB 固定环形解压缓冲，LZ4 解压吞吐量 $\ge 2.5\,\text{GB/s}$，单次文件解压耗时严格 $\le 0.05\,\text{ms}$。

---

## 5. 错误矩阵、安全断言与边界守卫 (Error Matrix & Safety Bounds)

| 错误代码 (Spec 28) | 触发判定条件 | 发生子系统/算子 | 严重级别 | 系统降级与自愈策略 |
|---|---|---|---|---|
| `ERR_VFS_FILE_NOT_FOUND` | 虚拟路径在全量挂载栈中均未命中 | Layer-M / VFS | P2 (Medium) | 返回空指针，允许调用方执行默认占位资产回退。 |
| `ERR_VFS_MOUNT_STACK_OVERFLOW` | 挂载层总数超过 64 层限制 | Layer-M / Mount | P1 (High) | 拒绝挂载新 Mod，保护全局栈内存稳定。 |
| `ERR_VFS_PATH_ESCAPE_ATTEMPT` | 路径字符串包含 `../` 企图逃逸沙箱 | Layer-M / Security | P0 (Critical) | 拦截恶意访问并断开 Mod 加载通道。 |
| `ERR_VFS_CRC_CORRUPTED` | 解压数据 CRC32 校验与元数据不匹配 | Layer-M / Codec | P1 (High) | 丢弃损坏资源，强制回退至底层官方版本。 |

---

## 6. 测试用例与环境 (Conformance Test Fixtures)

### 6.1 三层挂载覆盖与路径优先级测试夹具 (Test Fixture: Layer Override Precedence)
- **测试配置**：
  - Core 层定义 `vfs://config.json`（内容 `"version": 1`，优先级 0）；
  - Mod A 定义同名文件（内容 `"version": 2`，优先级 200）；
  - Mod B 定义同名文件（内容 `"version": 3`，优先级 300）；
  - 调用 `ResolveFile()` 并读取内容；
- **断言门禁**：
  1. 路径解析准确返回 Mod B 版本，读取内容版本号恒等于 3；
  2. 路径解析耗时严格 $\le 8.0\,\text{ns}$。

### 6.2 Mod 动态热卸载平滑回退测试夹具 (Test Fixture: Dynamic Unload Fallback Invariant)
- **测试配置**：
  - 在用例 6.1 基础上调用 `UnloadModLayer(ModB_ID)`；
  - 再次调用 `ResolveFile()` 读取 `vfs://config.json`；
- **断言门禁**：
  1. VFS 条目瞬时无缝回退至 Mod A 版本，读取内容版本号恒等于 2；
  2. 整个卸载与回退过程耗时 $\le 0.05\,\text{ms}$，零句柄失效异常与内存泄漏。

### 50,000 文件高并发 VFS 查找压测门禁 (Test Fixture: 50k VFS Lookups Stress)
- **测试配置**：
  - 场景装填 32 个 Mod 挂载层，包含 50,000 个离散虚拟文件条目，执行并发路径检索；
- **断言门禁**：
  1. 50,000 次路径解析总耗时严格 $\le 0.35\,\text{ms}$（单核耗时）；
  2. 物理内存常驻稳定在 $\le 4.0\text{MB}$，AddressSanitizer 检出内存泄漏恒等于 $0\,\text{Bytes}$。
