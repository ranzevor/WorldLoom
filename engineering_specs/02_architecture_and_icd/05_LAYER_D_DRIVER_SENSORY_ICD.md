# [WorldLoom-SPEC-ICD-004] Layer-D 驱动层与 Layer-S 感知层接口控制说明书 (Layer-D & Layer-S Sensory Interface - Interface Control Document)

> **文档唯一编号**：`WorldLoom-SPEC-ICD-004`  
> **文档修订**：`v1.0.0`  
> **WorldLoom 设计依据**：`docs/design/10-sensory-layer.md`, `docs/design/07-driver-algorithm-framework.md`, `docs/design/02-five-layer-architecture.md`, `docs/design/26-protocol-normative-specification.md`  
> **工程依赖**：`[Ref: WorldLoom-SPEC-REQ-001 §2 AXIOM-007]`, `[Ref: WorldLoom-SPEC-REQ-001 §3 FR-D01~D06, FR-S01~S04]`, `[Ref: WorldLoom-SPEC-REQ-005 §2~§5]`, `[Ref: WorldLoom-SPEC-REQ-006 §1~§4]`, `[Ref: WorldLoom-SPEC-ARCH-001 §1, §5]`  

---

## 1. D-S 跨层单向物理刺激与空间几何传递模型 (Layer-D to Layer-S Data Exchange Topology)

### 1.1 单向因果交互拓扑 (Unidirectional Causal Flow)
依据 AXIOM-007 单向协议防火墙公理，Layer-D（驱动与物理层）的计算输出作为 Layer-S（空间感知层）的权威输入源。Layer-S 仅持有由 Layer-D 生成的不可变数据切片与事件队列，严禁任何逆向调用或指针逃逸：

```
+---------------------------------------------------------------------------------------------------+
| [Layer-D: 驱动与物理环境层]                                                                       |
| 1. Minkowski Swept CCD 物理运动计算 ──► 输出 [最新实体空间坐标与朝向 TransformPOD]                  |
| 2. 物理碰撞动能冲击与武器激发       ──► 激发 [声学物理发声事件流 AcousticStimulusEventStream]       |
| 3. 元胞微气候与野火偏微分扩散       ──► 输出 [元胞烟雾浓度与光照场 CellularVisualBlocker]          |
| 4. 动态障碍物阻断与场景边界更新     ──► 提交 [空间障碍物线段切片 ObstacleSegmentSlice]             |
+------------------------------------+--------------------------------------------------------------+
                                     │ (帧内无锁内存切片传递 std::span<const T>)
                                     ▼
+---------------------------------------------------------------------------------------------------+
| [Layer-S: 空间感知计算层]                                                                         |
| 1. 观察者视锥几何裁剪 (Frustum Culling) 基于 TransformPOD 进行空间点乘与角度剔除                   |
| 2. 视线遮挡 (LOS Raycast) 结合 ObstacleSegmentSlice (BVH) 与 CellularVisualBlocker (烟雾透光率)   |
| 3. 声学对数衰减 (Acoustic Decay) 消费 AcousticStimulusEventStream，计算穿墙损耗与到达分贝         |
| 4. 视听融合封包，输出 ObservationEventPDU 注入 Layer-N 认知总线                                   |
+---------------------------------------------------------------------------------------------------+
```

---

## 2. D-S 接口数据结构与紧凑二进制内存排布 (Binary Memory Layout & Data Contracts)

### 2.1 物理发声事件结构体 (AcousticStimulusEvent: 32 Bytes)
当 Layer-D 发生物理刚体碰撞、枪声激发、脚步落地或元胞剧烈爆炸时，驱动层向声学事件环形缓冲区提交定长 32 字节的紧凑发声事件：

```cpp
enum class AcousticCategory : uint16_t {
    FOOTSTEP_WALK    = 0x0001, // 普通脚步声 (40 dB)
    FOOTSTEP_SPRINT  = 0x0002, // 奔跑脚步声 (55 dB)
    GUNSHOT_FIRE     = 0x0003, // 枪械开火 (120 dB)
    EXPLOSION_BLAST  = 0x0004, // 剧烈爆炸 (140 dB)
    MELEE_IMPACT     = 0x0005, // 物理钝击碰撞 (70 dB)
    DOOR_INTERACTION = 0x0006, // 开关门撞击声 (60 dB)
    VOICE_SHOUT      = 0x0007  // 呼喊求救声 (75 dB)
};

#pragma pack(push, 1)
struct alignas(16) AcousticStimulusEvent {
    EntityHandle     emitter_handle;     // 发声源实体代数句柄 (8B)
    float            origin_pos[2];      // 发声源二维物理世界坐标 (8B)
    float            base_decibels_spl;  // 1米处基准声压级 (dB SPL) (4B)
    float            dominant_frequency; // 主频率 (Hz, 用于空气吸收计算) (4B)
    AcousticCategory category;           // 发声类别枚举 (2B)
    uint16_t         reserved_padding;   // 对齐填充 (2B)
    uint32_t         stimulated_tick;    // 激发的全局世界 Tick (4B)
};
#pragma pack(pop)
static_assert(sizeof(AcousticStimulusEvent) == 32, "AcousticStimulusEvent must be exactly 32 bytes");
static_assert(alignof(AcousticStimulusEvent) == 16, "AcousticStimulusEvent must align to 16 bytes");
```

### 2.2 元胞环境视觉阻挡切片 (CellularVisualBlocker: 16 Bytes)
Layer-S 遍历视线路径上的元胞时，直接读取 Layer-D 双缓冲网格的几何光照与烟雾浓度切片：

```cpp
#pragma pack(push, 1)
struct alignas(16) CellularVisualBlocker {
    uint16_t tile_coord_x;       // 元胞 X 坐标 [0, 1023] (2B)
    uint16_t tile_coord_y;       // 元胞 Y 坐标 [0, 1023] (2B)
    float    smoke_opacity;      // 烟雾透光遮挡率 [0.0f: 清澈, 1.0f: 完全遮挡] (4B)
    float    flame_radiance;     // 火焰发光辐射度 (Lux) (4B)
    uint32_t environmental_flags;// 环境标志位 (0x01: ON_FIRE, 0x02: HEAVY_FOG) (4B)
};
#pragma pack(pop)
static_assert(sizeof(CellularVisualBlocker) == 16, "CellularVisualBlocker must be exactly 16 bytes");
```

### 2.3 D-S 跨层帧级数据交换容器 (DriverToSensoryExchangeBuffer)

```cpp
template <uint32_t kMaxAcousticEvents = 1024>
class alignas(64) DriverToSensoryExchangeBuffer {
public:
    DriverToSensoryExchangeBuffer() : event_count_(0) {}

    void Reset() noexcept { event_count_ = 0; }

    [[nodiscard]] bool EmitAcousticStimulus(
        EntityHandle emitter,
        float x, float y,
        float base_db,
        AcousticCategory cat,
        uint32_t current_tick
    ) noexcept {
        if (event_count_ >= kMaxAcousticEvents) [[unlikely]] {
            return false; // 队列满，触发限流
        }

        events_[event_count_++] = AcousticStimulusEvent{
            .emitter_handle = emitter,
            .origin_pos = {x, y},
            .base_decibels_spl = base_db,
            .dominant_frequency = 1000.0f,
            .category = cat,
            .reserved_padding = 0,
            .stimulated_tick = current_tick
        };
        return true;
    }

    [[nodiscard]] std::span<const AcousticStimulusEvent> GetAcousticEvents() const noexcept {
        return std::span<const AcousticStimulusEvent>(events_.data(), event_count_);
    }

private:
    std::array<AcousticStimulusEvent, kMaxAcousticEvents> events_;
    uint32_t event_count_;
};
```

---

## 3. 视听刺激管道提取与时间对齐算法 (Stimulus Extraction & Synchronization Pipeline)

### 3.1 碰撞与物理交互声学事件提取算法 (Acoustic Ingestion Algorithm)

```cpp
void ExtractAcousticStimuliFromCollisions(
    std::span<const ContactConstraint> contacts,
    DriverToSensoryExchangeBuffer<1024>& sensory_exchange,
    uint32_t current_tick
) noexcept {
    for (const auto& contact : contacts) {
        // 计算法向相对冲击动能 Ek = 0.5 * m_eff * v_rel^2
        float relative_impact_velocity = std::abs(contact.relative_normal_velocity);
        if (relative_impact_velocity < 1.0f) continue; // 低速微摩擦不发声

        // 冲击能量映射为声压级 (dB SPL)
        float sound_db = 40.0f + 20.0f * std::log10(relative_impact_velocity * 2.0f);
        sound_db = std::clamp(sound_db, 40.0f, 130.0f);

        AcousticCategory cat = (sound_db > 90.0f) ? AcousticCategory::EXPLOSION_BLAST : AcousticCategory::MELEE_IMPACT;

        sensory_exchange.EmitAcousticStimulus(
            contact.entity_a,
            contact.contact_point[0],
            contact.contact_point[1],
            sound_db,
            cat,
            current_tick
        );
    }
}
```

### 3.2 视线穿透元胞烟雾场衰减查询 (Cellular Smoke Ray Traversal)

```cpp
[[nodiscard]] float ComputeSmokeLOSAttenuation(
    float start_x, float start_y,
    float end_x, float end_y,
    const DualBufferedCellularField& cellular_field
) noexcept {
    // 采用 Bresenham / DDA 快速光栅化步进算法遍历相交元胞
    float total_transmittance = 1.0f;
    const auto* grid = cellular_field.ReadBuffer();

    int32_t x0 = static_cast<int32_t>(start_x);
    int32_t y0 = static_cast<int32_t>(start_y);
    int32_t x1 = static_cast<int32_t>(end_x);
    int32_t y1 = static_cast<int32_t>(end_y);

    int32_t dx = std::abs(x1 - x0);
    int32_t dy = std::abs(y1 - y0);
    int32_t sx = (x0 < x1) ? 1 : -1;
    int32_t sy = (y0 < y1) ? 1 : -1;
    int32_t err = dx - dy;

    while (true) {
        if (x0 >= 0 && x0 < 1024 && y0 >= 0 && y0 < 1024) {
            uint32_t idx = y0 * 1024 + x0;
            float moisture = grid[idx].moisture;
            float temperature = grid[idx].temperature;

            // 若元胞处于高温燃烧状态，释放浓烟阻挡视线
            if (temperature > 200.0f) {
                float smoke_density = (temperature - 200.0f) / 400.0f * (1.0f - moisture);
                smoke_density = std::clamp(smoke_density, 0.0f, 0.95f);
                total_transmittance *= (1.0f - smoke_density);

                if (total_transmittance < 0.05f) {
                    return 0.0f; // 浓烟完全阻断视线
                }
            }
        }

        if (x0 == x1 && y0 == y1) break;
        int32_t e2 = 2 * err;
        if (e2 > -dy) { err -= dy; x0 += sx; }
        if (e2 < dx)  { err += dx; y0 += sy; }
    }

    return total_transmittance;
}
```

---

## 4. 错误矩阵、越界保护与降级策略 (Error Matrix & Safety Bounds)

| 错误代码 (Spec 28) | 触发判定条件 | 发生子系统/算子 | 严重级别 | 系统降级与自愈策略 |
|---|---|---|---|---|
| `ERR_SENSORY_ACOUSTIC_QUEUE_FULL` | 单帧物理碰撞激发的声学事件数 $> 1024$ | Layer-D $\to$ Layer-S | P2 (Medium) | 依据分贝强度执行 Top-K 优先队列截断，丢弃 $< 50\text{dB}$ 微弱发声。 |
| `ERR_SENSORY_COORDINATE_NAN_INF` | 传递的实体物理坐标出现 NaN 或 Inf | Layer-D / Export | P1 (High) | 算子级 `std::isnan` 拦截，强制重置坐标为 $(0.0, 0.0)$，阻止污染传播。 |
| `ERR_SENSORY_CELLULAR_INDEX_OUT_OF_BOUNDS` | 视线采样超出 $[0, 1023]$ 网格边界 | Layer-S / Raycast | P2 (Medium) | 自动将采样点坐标截断（Clamp）至网格物理边缘。 |
| `ERR_SENSORY_SLICE_REV_MISMATCH` | 感知计算读取的坐标版本落后当前 Tick | Layer-S / Sync | P1 (High) | 强制重新拉取最新版本切片，记录时钟抖动指标。 |

---

## 5. 测试用例与环境 (Conformance Test Fixtures)

### 5.1 真实物理碰撞激发声学事件测试夹具 (Test Fixture: Collision Acoustic Emission)
- **测试配置**：
  - 两个质量为 $80.0\text{kg}$ 的真实物理实体以相对速度 $v_{\text{rel}} = 10.0\text{m/s}$ 发生正面碰撞；
  - 触发 `ExtractAcousticStimuliFromCollisions()`；
- **断言门禁**：
  1. `sensory_exchange` 队列精准生成 1 条 `AcousticStimulusEvent`；
  2. 计算声级严格等于 $40.0 + 20.0 \times \log_{10}(20.0) \approx 66.02\,\text{dB SPL}$（误差 $\le 0.05\text{dB}$）；
  3. 事件坐标与碰撞接触点坐标 100% 逐位一致。

### 5.2 真实野火元胞浓烟视线衰减测试夹具 (Test Fixture: Wildfire Smoke LOS Attenuation)
- **测试配置**：
  - 观察者位于 $(100.0, 100.0)$，目标位于 $(110.0, 100.0)$，中间连线跨越 10 个元胞；
  - 在中间 3 个元胞注入高温燃烧状态（$T = 500.0^\circ\text{C}, \text{moisture} = 0.0$）；
- **断言门禁**：
  1. `ComputeSmokeLOSAttenuation()` 返回透光率严格 $< 0.10$（视线显著受阻）；
  2. 观察者对目标的最终视觉置信度按该透光率连乘衰减，低于门限自动转为不可见。

### 5.3 真实 2,000 实体 D-S 跨层切片高通量压测门禁 (Test Fixture: 2000 Entity D-S Stress)
- **测试配置**：
  - 实例化 2,000 个在世界内运动的实体，同时产生 500 个瞬时发声事件与全网格微气候模拟；
  - Layer-S 全量消费 D-S 切片并执行视听求交；
- **断言门禁**：
  1. 单帧 D-S 跨层切片打包、事件投递与光栅化遍历总耗时严格 $\le 0.40\text{ms}$（单核耗时）；
  2. 内存常驻保持恒定（$\le 12.0\text{MB}$），零堆内存动态扩容，AddressSanitizer 检出内存泄漏恒等于 $0\,\text{Bytes}$。
