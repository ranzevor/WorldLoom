# [WorldLoom-SPEC-LLD-N02] Layer-N 情境记忆库详细设计说明书 (Episodic Memory Store - Low-Level Design)

> **文档唯一编号**：`WorldLoom-SPEC-LLD-N02`  
> **文档修订**：`v1.0.0`  
> **WorldLoom 设计依据**：`docs/design/09-character-and-agent-system.md`, `docs/design/22-epistemic-knowledge-model.md`, `docs/design/08-narrative-llm-system.md`, `docs/design/02-five-layer-architecture.md`  
> **工程依赖**：`[Ref: WorldLoom-SPEC-REQ-001 §3 FR-N02]`, `[Ref: WorldLoom-SPEC-REQ-004 §2]`, `[Ref: WorldLoom-SPEC-REQ-008 §2.1]`, `[Ref: WorldLoom-SPEC-ARCH-001 §1, §5]`, `[Ref: WorldLoom-SPEC-LLD-N01 §1~§3]`  

---

## 1. 128 槽位定长情境记忆库内存架构 (128-Slot Fixed Memory Store Layout)

### 1.1 单智能体定长连续内存拓扑 (Memory Topology & Zero Allocation)
为了杜绝海量 NPC 在长时间世界演化中发生堆内存碎片与频繁 GC，WorldLoom 智能体情境记忆库强制采用定长 128 槽位的紧凑连续物理内存（单智能体占用 $128 \times 64\text{B} = 8.0\text{KB}$）：

```
[ 智能体认知上下文: FixedAgentMemoryStore (128 槽位连续数组, 8.0KB, 64B Cache对齐) ]
Slot:       0                    1                    2          ...         127
MemoryNode: [ MemoryNode_0 ]     [ MemoryNode_1 ]     [ MemoryNode_2 ] ...   [ MemoryNode_127 ]
            ├─ memory_id         ├─ memory_id         ├─ memory_id
            ├─ timestamp_tick    ├─ timestamp_tick    ├─ timestamp_tick
            ├─ spatial_pos[3]    ├─ spatial_pos[3]    ├─ spatial_pos[3]
            ├─ significance      ├─ significance      ├─ significance
            ├─ primary_actor_idx ├─ primary_actor_idx ├─ primary_actor_idx
            ├─ feature_hash      ├─ feature_hash      ├─ feature_hash
            └─ summary_tokens[8] └─ summary_tokens[8] └─ summary_tokens[8]
```

### 1.2 紧凑情境记忆节点结构体 (EpisodicMemoryNode: 64 Bytes)

```cpp
#pragma pack(push, 1)
struct alignas(64) EpisodicMemoryNode {
    uint32_t memory_id;                  // 记忆唯一递增序号 (4B)
    uint64_t timestamp_tick;             // 事件发生时的世界 Tick 时钟 (8B)
    float    spatial_pos[3];             // 事件发生的三维物理空间坐标 (12B)
    float    significance;               // 事件固有显著性评分 S ∈ [0.0f, 1.0f] (4B)
    uint32_t primary_actor_idx;          // 关联的主要互动实体索引 (4B)
    uint32_t event_type_id;              // 事件类别枚举 (4B)
    uint32_t context_feature_hash;       // 32 位语义 SimHash 特征哈希 (4B)
    std::array<uint16_t, 8> summary_tokens; // 8 个紧凑语义摘要 Token 序列 (16B)
    uint16_t access_count;               // 历史被激活召回次数 (2B)
    uint16_t reserved_flags;             // 记忆标志位 (0x01: TRAUMATIC, 0x02: PERMANENT) (2B)
    uint32_t reserved_padding;           // 严格填充补齐至 64 字节 (4B)
};
#pragma pack(pop)
static_assert(sizeof(EpisodicMemoryNode) == 64, "EpisodicMemoryNode must be exactly 64 bytes");
static_assert(alignof(EpisodicMemoryNode) == 64, "EpisodicMemoryNode must have 64-byte alignment");
```

---

## 2. 艾宾浩斯双曲时间衰减检索评分模型 (Ebbinghaus Hyperbolic Decay Model)

### 2.1 形式化综合检索评分方程 (Retrieval Formalism)
当智能体因当前动机、环境刺激或对话请求触发记忆检索时，对所有存活记忆节点 $ep_i$ 计算激活度评分 $Score(ep_i, q)$：

$$Score(ep_i, q) = Significance(ep_i) \cdot \frac{1}{1 + \lambda \cdot \Delta t} \cdot \left( \alpha \cdot \text{SimHashSimilarity}(\mathbf{h}_q, \mathbf{h}_{ep_i}) + \beta \cdot \frac{1}{1 + \frac{\|\mathbf{P}_q - \mathbf{P}_{ep_i}\|}{d_{\text{ref}}}} + \gamma \cdot \mathbb{I}(\text{Actor}_q == \text{Actor}_{ep_i}) \right)$$

- **时间衰减分量**：$\Delta t = (Tick_{\text{current}} - Tick_{\text{event}}) \times 0.016666\,\text{s}$，衰减率 $\lambda = 0.005\,\text{s}^{-1}$；
- **权重超参数公理**：$\alpha = 0.50$（语义相似度），$\beta = 0.30$（空间距离临近度），$\gamma = 0.20$（主体关联契合度）；
- **访问增强机制**：每被召回激活一次，该记忆节点有效显著性瞬时补偿：$Significance \leftarrow \min(1.0, Significance + 0.05)$。

---

## 3. Top-K 激活检索与环形覆盖淘汰流水线 (Top-K Retrieval & Eviction Pipeline)

### 3.1 预分配小顶堆 Top-K 极速检索算法 (Zero-Heap Top-K Search)

```cpp
struct MemoryRetrievalQuery {
    float    query_pos[3];
    uint32_t query_actor_idx;
    uint32_t query_feature_hash;
    uint64_t current_tick;
};

struct ScoredMemory {
    uint32_t slot_idx = 0;
    float    score = -1.0f;
    constexpr auto operator<=>(const ScoredMemory& o) const noexcept = default;
};

template <uint32_t kK = 5>
class alignas(64) TopKMemoryCollector {
public:
    TopKMemoryCollector() { count_ = 0; }

    void Consider(uint32_t slot, float score) noexcept {
        if (count_ < kK) {
            heap_[count_++] = ScoredMemory{ .slot_idx = slot, .score = score };
            std::push_heap(heap_.begin(), heap_.begin() + count_, std::greater<ScoredMemory>{});
        } else if (score > heap_[0].score) {
            std::pop_heap(heap_.begin(), heap_.end(), std::greater<ScoredMemory>{});
            heap_[kK - 1] = ScoredMemory{ .slot_idx = slot, .score = score };
            std::push_heap(heap_.begin(), heap_.end(), std::greater<ScoredMemory>{});
        }
    }

    [[nodiscard]] std::span<const ScoredMemory> GetResults() const noexcept {
        return std::span<const ScoredMemory>(heap_.data(), count_);
    }

private:
    std::array<ScoredMemory, kK> heap_;
    uint32_t count_;
};
```

### 3.2 槽位满溢淘汰与覆写算子 (Victim Eviction Pipeline)

```cpp
template <uint32_t kCapacity = 128>
class alignas(64) FixedAgentMemoryStore {
public:
    FixedAgentMemoryStore() : count_(0) {}

    // 插入新记忆节点 (槽位满时触发智能评分淘汰)
    void InsertMemory(const EpisodicMemoryNode& new_node) noexcept {
        if (count_ < kCapacity) {
            nodes_[count_++] = new_node;
            return;
        }

        // 槽位已满: 单遍扫描找到当前保留分最低的淘汰受害者 (Victim)
        uint32_t victim_idx = 0;
        float min_retention_score = 1e9f;

        for (uint32_t i = 0; i < kCapacity; ++i) {
            if (nodes_[i].reserved_flags & 0x02) continue; // 永久锁死核心记忆不淘汰

            uint64_t age_ticks = new_node.timestamp_tick - nodes_[i].timestamp_tick;
            float age_seconds = static_cast<float>(age_ticks) * 0.016666f;
            float retention_score = nodes_[i].significance * (1.0f / (1.0f + 0.005f * age_seconds)) * 
                                    (1.0f + 0.05f * nodes_[i].access_count);

            if (retention_score < min_retention_score) {
                min_retention_score = retention_score;
                victim_idx = i;
            }
        }

        nodes_[victim_idx] = new_node;
    }

    // 执行 Top-K 极速检索
    template <uint32_t kK = 5>
    [[nodiscard]] std::array<uint32_t, kK> QueryTopK(const MemoryRetrievalQuery& q) const noexcept {
        TopKMemoryCollector<kK> collector;

        for (uint32_t i = 0; i < count_; ++i) {
            const auto& node = nodes_[i];
            
            // 1. 计算时间衰减因子
            uint64_t delta_ticks = (q.current_tick >= node.timestamp_tick) ? (q.current_tick - node.timestamp_tick) : 0;
            float dt_sec = static_cast<float>(delta_ticks) * 0.016666f;
            float time_decay = 1.0f / (1.0f + 0.005f * dt_sec);

            // 2. 计算 SimHash 语义特征相似度 (汉明距离快速计算)
            uint32_t xor_hash = q.query_feature_hash ^ node.context_feature_hash;
            int hamming_dist = __builtin_popcount(xor_hash);
            float semantic_sim = 1.0f - (static_cast<float>(hamming_dist) / 32.0f);

            // 3. 计算空间欧氏距离临近度
            float dx = q.query_pos[0] - node.spatial_pos[0];
            float dy = q.query_pos[1] - node.spatial_pos[1];
            float dist = std::sqrt(dx * dx + dy * dy);
            float spatial_prox = 1.0f / (1.0f + dist / 20.0f);

            // 4. 计算主体关联度
            float actor_match = (q.query_actor_idx != UINT32_MAX && q.query_actor_idx == node.primary_actor_idx) ? 1.0f : 0.0f;

            // 5. 综合加权评分
            float total_score = node.significance * time_decay * (0.50f * semantic_sim + 0.30f * spatial_prox + 0.20f * actor_match);
            collector.Consider(i, total_score);
        }

        std::array<uint32_t, kK> result{};
        auto res_span = collector.GetResults();
        for (size_t i = 0; i < res_span.size(); ++i) {
            result[i] = res_span[i].slot_idx;
        }
        return result;
    }

private:
    std::array<EpisodicMemoryNode, kCapacity> nodes_;
    uint32_t count_;
};
```

---

## 4. 错误矩阵、安全断言与边界守卫 (Error Matrix & Safety Bounds)

| 错误代码 (Spec 28) | 触发判定条件 | 发生子系统/算子 | 严重级别 | 系统降级与自愈策略 |
|---|---|---|---|---|
| `ERR_MEMORY_STORE_CORRUPTED` | 记忆节点时戳出现未来时间（`tick > current_tick`） | Layer-N / MemoryStore | P1 (High) | 强制将时戳截断为当前 Tick，记录时间漂移告警。 |
| `ERR_MEMORY_ACCESS_OUT_OF_BOUNDS` | 访问索引超出 128 槽位上限 | Layer-N / MemoryStore | P0 (Critical) | 拦截指针越界，返回默认空记忆节点。 |
| `ERR_MEMORY_FEATURE_HASH_COLLISION` | 语义特征向量计算全零异常 | Layer-N / SimHash | P2 (Medium) | 自动注入基于事件类型枚举的默认特征指纹。 |

---

## 5. 测试用例与环境 (Conformance Test Fixtures)

### 5.1 真实双曲时间衰减与 Top-K 检索排序测试夹具 (Test Fixture: Decay & Retrieval Invariant)
- **测试配置**：
  1. 存入记忆 $M_1$（发生于 $1000\text{s}$ 前，显著性 $S=1.0$）；
  2. 存入记忆 $M_2$（发生于 $5\text{s}$ 前，显著性 $S=0.8$）；
  3. 执行无特殊上下文的检索查询；
- **断言门禁**：
  - $M_2$ 综合得分严格高于 $M_1$（近期强刺激优先于远期强刺激）；
  - 单次 128 槽位全量 Top-5 检索耗时严格 $\le 15.0\,\mu\text{s}$。

### 5.2 真实 SimHash 语义特征匹配与硬件单周期指令夹具 (Test Fixture: SimHash Popcount)
- **测试配置**：
  - 构造两组 32 位 SimHash 特征指纹，汉明距离为 4；
  - 触发 `__builtin_popcount` 距离计算；
- **断言门禁**：
  1. 相似度计算严格等于 $1.0 - (4 / 32.0) = 0.875$；
  2. 单次 SimHash 距离比对耗时 $\le 2.0\,\text{ns}$。

### 5.3 2,000 智能体情境记忆库并发检索压测门禁 (Test Fixture: 2000 Agent Memory Stress)
- **测试配置**：
  - 实例化 2,000 个活跃智能体情境记忆库（总内存常驻 $2000 \times 8\text{KB} = 16.0\text{MB}$）；
  - 单帧并发执行 2,000 次 Top-5 记忆检索与 500 次新记忆插入淘汰；
- **断言门禁**：
  1. 2,000 次全量检索与淘汰总耗时严格 $\le 0.40\,\text{ms}$（单核耗时）；
  2. 物理内存常驻稳定在 $\le 16.0\text{MB}$，零堆内存动态扩容，AddressSanitizer 检出内存泄漏恒等于 $0\,\text{Bytes}$。
