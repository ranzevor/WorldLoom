# [WorldLoom-SPEC-QA-006] Spec 18 官方 2D 样板世界全链路 60Hz 连续演化交付验收方案说明书 (Vertical Slice 2D Acceptance Test Plan & E2E Verification Spec)

> **文档唯一编号**：`WorldLoom-SPEC-QA-006`  
> **文档修订**：`v1.0.0`  
> **WorldLoom 设计依据**：`docs/design/18-reference-implementation-roadmap.md`, `docs/design/27-world-composition-and-conformance.md`, `docs/design/01-vision-and-principles.md`, `docs/design/02-five-layer-architecture.md`, `docs/design/16-observability-benchmark-security.md`  
> **工程依赖**：`[Ref: WorldLoom-SPEC-REQ-001 §1~§5]`, `[Ref: WorldLoom-SPEC-REQ-002 §1~§4]`, `[Ref: WorldLoom-SPEC-REQ-008 §1~§4]`, `[Ref: WorldLoom-SPEC-ARCH-001 §1~§6]`, `[Ref: WorldLoom-SPEC-ICD-001 §1~§4]`, `[Ref: WorldLoom-SPEC-ICD-002 §1~§4]`, `[Ref: WorldLoom-SPEC-ICD-007 §1~§4]`, `[Ref: WorldLoom-SPEC-QA-001 §1~§6]`, `[Ref: WorldLoom-SPEC-QA-002 §1~§6]`, `[Ref: WorldLoom-SPEC-QA-003 §1~§6]`, `[Ref: WorldLoom-SPEC-QA-004 §1~§6]`  

---

## 1. Spec 18 官方 2D 样板世界验收场景与全链路架构 (2D Vertical Slice Architecture)

### 1.1 样板世界场景规格（"Emerald Valley" / 翡翠峡谷）
- **空间与物理网格**：$1024\text{m} \times 1024\text{m}$ 连续网格，划分为两个 $512\text{m} \times 1024\text{m}$ 分布式 Shard 节点（Shard A / Shard B），接壤边缘设立 20m 幽灵镜像带；
- **环境元胞场**：$1024 \times 1024$ 双缓冲元胞微气候野火蔓延场、浅水流体动力学（SWE）水文径流与重力侵蚀、动态 NavMesh 漏斗寻路多边形；
- **实体承载规模**：
  - 2,000 个具备五阶段模态认知、马斯洛生理动机稳态、GOAP A* 动作规划与 MSNT 叙事树的自律 NPC；
  - 10,000 个基于空间哈希网格与 SIMD 加速的 Boids 协同鸟群；
  - 1,000 个活跃客户端并发连接，执行 60Hz 客户端预测（CSP）与 DeltaBlock 增量同步。

```
+───────────────────────────────────────────────────────────────────────────────────────────────────+
|               WorldLoom 官方 2D 样板世界五层状态采用与反馈端到端 (E2E) 运行拓扑                      |
|                                                                                                   |
|  [ 外部服务层 Layer-X ] ──► 60Hz 权威物理循环 | 四叉树 48m AOI 订阅 | 1400B DeltaBlock 广播       |
|           │                                                                                       |
|           ▼ (Spec 26 二进制协议帧反序列化与三级 Schema 校验)                                      |
|  [ 空间感知层 Layer-S ] ──► 极坐标视锥多边形裁剪 | DDA 浓烟透光衰减 | 对数声学平方反比广播        |
|           │                                                                                       |
|           ▼ (64B ObservationEventPDU 注入无锁 SPSC 管道)                                          |
|  [ 叙事认知层 Layer-N ] ──► Noisy-OR 贝叶斯信念融合 | 128 槽位记忆检索 | GOAP A* 逆向无堆动作规划  |
|           │                                                                                       |
|           ▼ (驱动指令与物理环境交互)                                                             |
|  [ 物理驱动层 Layer-D ] ──► 双缓冲元胞野火 PDE | 浅水方程 SWE | Minkowski CCD | 10k Boids SIMD    |
|           │                                                                                       |
|           ▼ (24B AtomicComponentPatch 汇聚于 BufferedPatchSet 线程独占缓冲区)                     |
|  [ 核心代数层 Layer-K ] ──► 256 位 Bloom Filter OCC 冲突仲裁 | 三层状态直和推导 | POSIX WAL 异步刷盘|
|                                                                                                   |
|  [ 扩展支撑层 Layer-M/P] ──► Wasm 沙箱运行时 | 依赖 DAG 求解 | CoW 时空分支树 | 3-Way Patch 合并  |
+───────────────────────────────────────────────────────────────────────────────────────────────────+
```

---

## 2. 全链路 7 大阶段端到端 (E2E) 闭环验证门禁 (E2E Verification Gates)

```
[ 阶段 1: 创作者与外部交互 ] ──► 自然语言 Prompt "生锈的铁剑" 编译为 SHA-256 不可变 ClassRevision 注册入表
              │
              ▼
[ 阶段 2: 空间感知与物理演化 ] ──► 铁剑掉落触发 Minkowski CCD 碰撞反弹与 80dB 撞击声，视锥生成观测包
              │
              ▼
[ 阶段 3: 认知与动机决策 ] ──► 智能体接收听觉刺激，Noisy-OR 融合发现铁剑，饥饿警戒触发 GOAP 拾取规划
              │
              ▼
[ 阶段 4: 内核状态直和推导 ] ──► 生成 PatchSet 补丁，Layer-K OCC 仲裁通过，三层推导生效并落盘 WAL
              │
              ▼
[ 阶段 5: 宏观生态 ODE 步进 ] ──► 每 600 Ticks 触发 M1 宏观 RK4 积分，生态平衡状态双向具象化投影
              │
              ▼
[ 阶段 6: 空间分片与网络同步 ] ──► 智能体跨越边界触发 2PC 跨服漫游原子转移，DeltaBlock 广播至 1,000 客户端
              │
              ▼
[ 阶段 7: 运维遥测与审计固化 ] ──► Wasm 脚本 Fuel 计量正常，指标环形缓冲输出遥测，写入 SHA-256 审计链
```

---

## 3. 四层符合性测试金字塔与验收指标断言 (Acceptance Metrics)

### 3.1 核心质量与性能验收指标断言表

| 验收维度 | 核心量化断言指标 | 验证测试套件编号 | 判定阈值要求 |
|---|---|---|---|
| **公理符合性** | AXIOM-001~007 形式化不变式检验 | `WorldLoom-SPEC-REQ-001` | 逐项检查不变量 |
| **物理定频性** | 60Hz 权威循环帧间隔 P99 抖动 | `WorldLoom-SPEC-LLD-X01` | 严格 $\le 20.0\,\mu\text{s}$ |
| **确定性重放** | 10,000 帧跨平台回放快照对比 | `WorldLoom-SPEC-QA-001` | SHA-256 哈希差异 $\equiv 0$ |
| **内存预算** | 256MB 静态物理常驻内存上限 | `WorldLoom-SPEC-REQ-008` | 物理内存 $\le 256.0\,\text{MB}$ |
| **内存安全性** | 动态堆内存分配与泄漏检测 | `WorldLoom-SPEC-REQ-002` | 运行期 Heap Alloc $= 0$，泄漏 $= 0\text{B}$ |
| **网络带宽** | 单客户端 60Hz 下行增量带宽 | `WorldLoom-SPEC-LLD-X03` | 平均带宽 $\le 32.5\,\text{KB/s}$ |
| **跨服漫游** | 2PC 跨服漫游原子流转总耗时 | `WorldLoom-SPEC-LLD-X05` | 耗时严格 $\le 16.66\,\text{ms}$（1 帧内） |
| **混沌容灾** | 50% 丢包网络下 2PC 超时回滚自愈率 | `WorldLoom-SPEC-QA-002` | 准备阶段超时 500ms 后恢复源状态 |
| **协议安全性** | AFL++ 1,000 万次变异包 Fuzzing | `WorldLoom-SPEC-QA-004` | 崩溃数 $= 0$，内存越界 $= 0$ |

---

## 4. 2D 世界端到端检查流程 (E2E Test Workflow)

1. 创建两个分片并启动 60Hz 服务循环与网络回环。
2. 创建 2,000 个智能体、10,000 个群集对象和 1,000 个客户端连接，固定世界定义、输入与随机种子。
3. 连续推进 3,600 帧，每帧依次处理网络输入、感知、心智提案、领域计算、内核结算、分片交接与广播；每 600 帧处理宏观 ODE 边界。
4. 使用单调时钟记录各阶段和整帧耗时，比较 16.66ms 帧预算；超限时记录对应负载与阶段并返回失败。
5. 检查最终实体、关系、行动、预约、资源和历史，结束所有实例后检查内存与资源释放。

---

## 5. 错误矩阵、安全断言与边界守卫 (Error Matrix & Safety Bounds)

| 错误代码 (Spec 28) | 触发判定条件 | 发生子系统/算子 | 严重级别 | 系统降级与自愈策略 |
|---|---|---|---|---|
| `ERR_ACCEPTANCE_INVARIANT_VIOLATION`| 核心公理或状态守恒在演化中被破坏 | E2E Harness | P0 (Critical) | 立即终止验收流程，导出快照与 WAL 用于回溯定位。 |
| `ERR_ACCEPTANCE_BUDGET_OVERRUN` | 单帧耗时超过 $16.66\text{ms}$ 硬预算 | E2E Harness | P0 (Critical) | 记录超时阶段性能 Profiling 剖析图谱并拦截交付。 |
| `ERR_ACCEPTANCE_MEMORY_LEAK_FATAL` | 演化结束后检出任何非零字节内存泄漏 | E2E Harness | P0 (Critical) | AddressSanitizer 拦截报错，判定规范实现不合规。 |

---

## 6. 验收交付物清单 (Deliverables)

- 世界定义、规则包、输入与随机种子。
- 程序版本、工具链、平台和运行配置。
- 状态、行动与事件轨迹，阶段耗时及资源占用。
- 失败输入、退出状态、首差位置和恢复后的世界状态。

运行输出保存在项目外部临时目录，核验后清理。
