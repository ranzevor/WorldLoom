# [WorldLoom-SPEC-REQ-007] 世界服务、应用协作、跨世界连接与 MCP 功能需求

> **文档唯一编号**：`WorldLoom-SPEC-REQ-007`  
> **文档修订**：`v1.8.0`  
> **WorldLoom 设计依据**：`docs/design/14-server-and-network.md`, `docs/design/13-mcp-and-external-agent.md`, `docs/design/02-five-layer-architecture.md`, `docs/design/26-protocol-normative-specification.md`  
> **工程依赖**：`[Ref: WorldLoom-SPEC-REQ-001 §2 AXIOM-004, AXIOM-007]`, `[Ref: WorldLoom-SPEC-REQ-001 §3 FR-X01~X05]`, `[Ref: WorldLoom-SPEC-REQ-002 §3.5]`  

---

## 0. 平台服务共同要求

### 0.1 实例、承载与应用绑定

按[世界服务契约](../../docs/design/14-server-and-network.md)及[实例关系](../../docs/design/20-world-meta-model.md#9-世界实例服务与应用关系)分别标识世界、分支、实例、服务节点和应用绑定。一个发布可创建多个独立实例，一个实例可服务多个应用，一个应用可绑定多个获授权实例。

每个状态作用域的采用资格可核对，接管采用单调代际或相应排他机制拒绝旧写者。装载、暂缓、恢复和卸载分别返回承载阶段、执行阶段、已推进范围及保存结果。实际权限由服务核对，运行管理与世界内容采用分别授权。

### 0.2 运行政策与查询执行

作者按时域、过程和范围配置后台、需求触发或显式推进及其组合，声明运行时间映射、预算、停止条件和中断恢复。客户端断线与应用关闭后按生效政策处理实例。

查询按[触发契约](../../docs/design/23-materialization-consistency-model.md#9-查询执行与变化触发)读取已采用边界或发起获准推进与补全。触发操作保留业务键、输入依赖、实际范围、采用与持久化回执，产生变化按对应类别政策检查。等待审核、能力缺失和未完成推进分别返回实际阶段和最后有效边界。

### 0.3 协作与世界连接

草稿编辑及合并共用[作者协作服务](../../docs/design/12-mod-plugin-world-package.md#8-多人及-agent-协作创作)，检查共同基线、字段差异及组合后的语义约束。应用绑定声明用途、角色、视图、操作及订阅要求，重连按实际模式和当前授权恢复事件覆盖或状态基线。

各世界独立，连接绑定两端实例、分支、版本、作用方向及范围，并检查两端授权、变化采用政策、语义和时间映射。共同操作保存准备、采用决定、端点回执及在途归属，暂停、停用、超时和单端恢复按真实阶段核对。

### 0.4 验收范围

按 EX-SERVICE-01 至 EX-SERVICE-09 检查独立实例、协作合并、多应用视图、推进及查询触发、分类补全、跨世界交接、时间映射和分支恢复。具体输入及预期由[30 号规格第 8 节](../../docs/design/30-contrasting-world-specifications.md#8-服务协作与世界连接场景)维护。

按 [EX-COMPAT-01 至 09](../../docs/design/30-contrasting-world-specifications.md#11-语义兼容与应用升级场景)检查能力需求、语义及输入范围、适配精度、共同误差、升级处置、报告依赖和实际版本目录。

### 0.5 语义兼容与应用升级

应用绑定关联版本化能力需求、实际提供能力、映射、适配范围及接入契约。兼容检查固定确切对象和运行配置，分别检查输入、结果、状态、历史、阶段与共同约束，报告保留判定、依据及适用范围。

世界升级按作者对应用或能力配置的阻止升级、同步迁移、暂缓接入或隔离使用处理，并核对应用接入契约。计划固定受影响绑定及采用条件，准备、决定、各方采用、保存和交付分别记录。未配置处置或必需条件不满足时维持源版本及有效状态，实例按生效运行政策继续或等待，采用前核对当前边界。隔离绑定关联确切历史边界或独立实例语境。规范由[14 号契约](../../docs/design/14-server-and-network.md#7-世界升级与应用兼容处置)及[27 号契约](../../docs/design/27-world-composition-and-conformance.md#4-使用方的能力需求)拥有。

### 0.6 分支创建与成果采用

按作者配置的创建政策固定历史来源和目标用途，继承来源或采用指定定义及政策，核对当前读取、创建和执行授权。世界过程、模型持久状态和历史来源按契约映射，任务、租约、审核、外部操作和目标执行资格分别核对。

成果采用先形成完整语义候选，检查身份、资源、预约、义务、因果、版本和政策，再按当前目标条件采用。准备、采用决定、世界结果及保存分别交付，场景由[EX-BRANCH-01 至 07](../../docs/design/30-contrasting-world-specifications.md#13-分支创建与成果采用场景)维护。

### 0.7 外部系统双向接入

支持作者配置外部系统连接、用途、数据与实际操作范围，连接管理、世界采用和外部访问执行分别授权。输入保留原始来源、消息身份、模式、单位和时间，按声明方式处理重复、迟到及修订，再进入对应世界流程。

实际操作在发送前保存稳定执行业务身份及许可依据，核对当前外部授权、预算和对端条件。接纳、执行、失败、部分完成、结果未知和世界采用分别交付，恢复先核对已有外部结果及对端去重能力。分支使用明确采用的连接，补偿形成新的获授权操作，语义及验收由[外部契约](../../docs/design/26-protocol-normative-specification.md#4-外部系统连接)和[EX-EXTERNAL-01 至 08](../../docs/design/30-contrasting-world-specifications.md#14-外部系统双向接入场景)维护。

### 0.8 控制绑定、资源预算与复用

服务核对向主体提交意图的真实来源、控制绑定及有效修订，按作者配置处理独占、协作、优先和控制交接。应用会话、观察视图和角色控制分别管理，行动及在途任务按实际阶段继续或结束。

资源预算工具核对真实授权、来源、单位、额度及父子范围，执行服务在共同准入边界预留并记录实际用量和结算。共享执行及复用分别记录真实工作、受益步骤和当前交付范围，恢复读取原业务操作、预留和来源。

对应主契约为[主体控制](../../docs/design/22-epistemic-knowledge-model.md#7-多来源控制与交接)、[资源预算](../../docs/design/11-command-and-creator-system.md#7-资源预算预留与结算)及[计算复用](../../docs/design/07-driver-algorithm-framework.md#8-计算缓存与跨语境复用)，验收使用 EX-CONTROL、EX-BUDGET 与 EX-REUSE 场景。

### 0.9 订阅、消费与数据生命周期

作者按用途配置完整事件、最新状态或二者及其交付恢复要求。服务固定订阅及流语境、初始快照和续接范围，保存事件消费、状态基线及各类确认，重连核对当前权限、缺失区间和实际可用来源。快照准备中的变化进入可恢复范围，积压、合并和窗口不足按模式及接入契约处理，原生状态广播配置通过对应适配接入。

平台数据按作者政策保留、归档、摘要或删除，计划核对真实处置权限、活动依赖、读取资格及受控副本，明确查询、恢复和历史能力影响。采用重新检查相关引用，归档取回验证、在线移除、缓存及备份处理分别确认，部分执行及重试按原操作恢复。数据处置恢复核对当前政策和已有存储结果。

主契约分别见[订阅恢复](../../docs/design/14-server-and-network.md#8-订阅交付与消费进度)、[播放消费](../../docs/design/29-presentation-interaction-and-immersion.md#7-持久消费与播放恢复)和[数据生命周期](../../docs/design/32-world-runtime-persistence-contract.md#数据保留归档与删除)，验收覆盖 EX-DELIVERY-01 至 08 及 EX-RETENTION-01 至 08。

## 1. 60Hz Dedicated Server 权威物理主循环与调度预算 (60Hz Dedicated Server Tick Loop)

本文 §0 定义平台服务共同要求，§1 至 §4 描述原生实时参考配置，其他世界使用所选时间、空间与模型配置。机器唤醒目标调整、空间同步范围和客户端预测分别保留其工程用途，世界采用、因果与到期义务按设计契约处理。§5 的 MCP 工作流覆盖创作、模型开发、实例协作、世界连接和世界参与。

### 1.1 严格实时主循环时钟管线与过载重置算法 (Strict Real-Time Clock Loop)
权威服务端以 Linux 原生 `CLOCK_MONOTONIC_RAW` 单调时钟驱动 60Hz 物理执行循环，单帧时间预算严格锁定为 $\Delta t_{\text{tick}} = 16.6666\dots\text{ms}$：

```cpp
// 严格纳秒级时间预算分配与丢帧防雪崩调度循环
void DedicatedServerTickPipeline(DedicatedServerRuntime& runtime) noexcept {
    using clock = std::chrono::steady_clock;
    constexpr auto kFrameBudget = std::chrono::nanoseconds(16666666); // 16.666ms
    auto next_target_time = clock::now();

    while (runtime.IsRunning()) {
        const auto tick_start_time = clock::now();

        // 1. 网络 I/O 收包与反序列化 (io_uring / epoll)
        runtime.PollNetworkPackets();

        // 2. Layer-K: 事务冲突比对、三层状态直和推导与原子提交 (预算: 2.500ms)
        runtime.ExecuteKernelStep();

        // 3. Layer-D: 连续碰撞检测 (CCD)、NavMesh 寻路与 Boids 群聚 (预算: 5.500ms)
        runtime.ExecuteDriverPhysicsStep();

        // 4. Layer-D: 2D 双缓冲元胞微气候与野火扩散 (预算: 2.000ms)
        runtime.ExecuteCellularStep();

        // 5. Layer-S: 视锥多边形裁剪、BVH 视线遮挡与声学衰减 (预算: 3.000ms)
        runtime.ExecuteSensoryStep();

        // 6. Layer-N: 认知信念演化、情境记忆衰减与 GOAP 规划 (预算: 2.000ms)
        runtime.ExecuteNarrativeStep();

        // 7. Layer-X: QuadTree 视距裁剪与 DeltaBlock 广播封包 (预算: 1.000ms)
        runtime.ExecuteReplicationAndBroadcasting();

        // 8. 帧末时间对齐与睡眠补偿
        next_target_time += kFrameBudget;
        const auto current_time = clock::now();
        if (current_time < next_target_time) {
            std::this_thread::sleep_until(next_target_time);
        } else {
            // 发生物理帧超时: 记录超载并重置目标时钟，防止级联追帧雪崩
            runtime.RecordOverrunMetric(current_time - tick_start_time);
            next_target_time = current_time;
        }
    }
}
```

---

## 2. 空间兴趣管理 QuadTree 视距裁剪与 DeltaBlock 增量同步 (Spatial Interest Management)

### 2.1 空间四叉树空间划分与 AOI 视距拓扑 (QuadTree AOI Topology)
空间物理世界划分为分层 QuadTree 空间索引，每个活跃客户端维护半径为 $R_{\text{interest}} = 50.0\text{m}$ 的圆形关注区域（Area of Interest, AOI）：

```cpp
struct alignas(32) ClientInterestArea {
    uint32_t client_id;              // 客户端网络连接 ID (4B)
    float    view_center[2];         // 玩家当前物理坐标 (8B)
    float    radius_meters;          // 关注半径 (默认: 50.0f) (4B)
    uint64_t last_sync_tick;         // 上次同步的世界版本 Tick (8B)
    uint32_t visible_entities_count; // 当前可见实体数量 (4B)
    uint8_t  reserved[4];            // 对齐填充 (4B)
};
static_assert(sizeof(ClientInterestArea) == 32, "ClientInterestArea must be 32 bytes");
```

### 2.2 实体进出 AOI 状态机与 DeltaBlock 增量打包 (DeltaBlock Packing)
- **进出事件判定**：
  1. **Enter AOI**：实体首次进入客户端关注半径，按接收者权限和感知范围生成完整可读基线（`PDU_ENTITY_SPAWN`）。
  2. **Inside AOI (Dirty Sync)**：在同一授权视图中打包可见变化的字段掩码与差分字节流（`DeltaBlock`）。
  3. **Leave AOI**：实体移出关注半径，下发客户端缓存的销毁或休眠指令（`PDU_ENTITY_DESPAWN`，仅需 8 字节句柄），世界实体与远端义务继续按其模型运行。
- **带宽指标约束**：单客户端 60Hz 差分同步下行带宽严格限制在 $\le 128\text{KB/s}$。

---

## 3. 客户端预测 (CSP)、状态对齐与权威回滚重放 (Client-Side Prediction & Reconciliation)

### 3.1 客户端输入环形缓冲区与预测方程 (Client Prediction Equations)
客户端在本地本地按 60Hz 连续收集用户操作，立即在本地推演物理状态并记录未决输入序列：

$$\vec{P}_{\text{client}}(k+1) = \vec{P}_{\text{client}}(k) + \vec{v}_{\text{client}}(k) \cdot \Delta t + \text{ApplyInput}(I_k)$$

```cpp
struct ClientInputPacket {
    uint32_t sequence_id;      // 客户端自增输入序号 (4B)
    uint64_t client_timestamp; // 客户端采样纳秒时间戳 (8B)
    float    move_axis[2];     // 移动输入轴向量 (8B)
    uint32_t button_bitmask;   // 动作按键位图 (4B)
};
```

### 3.2 服务端权威快照对齐与回滚重放 (Server Reconciliation)
当客户端收到服务端权威快照 $\langle \text{ack\_seq\_id}, \vec{P}_{\text{server}} \rangle$ 时，执行误差判定：

$$\Delta \vec{P}_{\text{error}} = \|\vec{P}_{\text{client}}(\text{ack\_seq\_id}) - \vec{P}_{\text{server}}\|$$

1. **若 $\Delta \vec{P}_{\text{error}} \le 0.05\text{m}$**：判定为正常浮点微小容差，执行平滑指数衰减插值融合（Exponential Smoothing）；
2. **若 $\Delta \vec{P}_{\text{error}} > 0.05\text{m}$**：判定发生预测漂移，客户端执行强硬回滚重放（Reconciliation）：
   - 将本地状态强制重置为 $\vec{P}_{\text{server}}$；
   - 从环形缓冲区取出所有尚未被服务端 ACK 的输入 $I_k \in [\text{ack\_seq\_id} + 1, \text{latest\_seq\_id}]$；
   - 在 1 帧内按序重新推演全量未决输入，瞬间纠偏至最新预测坐标。

---

## 4. 分布式空间分片与两阶段提交跨服漫游协议 (Distributed Sharding & 2PC Handoff)

### 4.1 空间分片边界与 $20.0\text{m}$ 幽灵镜像带 (Ghost Proxy Band)
世界被划分为若干空间分片节点（Shard-A, Shard-B）。在分片接壤边界两侧各向外延伸 $20.0\text{m}$ 建立**幽灵镜像带（Ghost Margin）**：
- 处于幽灵带内的实体，在相邻分片节点维持只读影子镜像（Ghost Proxy）；
- 影子镜像仅接收主节点的增量位置同步，用于满足跨边界视听求交与物理碰撞检测。

### 4.2 2PC 跨服漫游协议状态机时序 (Two-Phase Commit Handoff FSM)

本参考配置使用持久协调记录和可核对代际的归属目录。每次交接携带稳定交接身份、实例与分支、持久对象身份、源代际、目标节点、完整状态及必要行动和待办。节点本地句柄通过映射保存。

| 阶段 | 源节点与协调记录 | 目标节点 |
|---|---|---|
| 准备 | 冻结对应对象写入，保存源状态和交接记录，发送 `HANDOFF_PREPARE` | 校验完整输入与容量，持久保存准备状态，返回 `PREPARE_ACK` |
| 决定 | 持久记录唯一采用决定，归属目录以新代际切换采用资格，拒绝源代际写入 | 依据交接身份及持久决定核对目标资格 |
| 采用 | 按决定记录源端退出并发送或重发 `HANDOFF_COMMIT` | 幂等采用对象、行动和待办，返回目标采用及保存回执 |
| 完成 | 核对目标回执后释放可回收的源端物理资源，保留恢复所需记录 | 按目标资格提供服务，后续重复请求返回已有结果 |
| 放弃 | 确认尚无采用决定后，持久记录放弃，恢复源端资格并发送 `HANDOFF_ABORT` | 核对放弃决定后释放准备槽位，保留终态以处理迟到消息 |

本配置的准备等待预算为 500ms，超时触发决定核对。能够确认并持久记录放弃时执行放弃流程，已决定采用时继续核对及恢复目标采用。决定暂时无法确认时保留冻结状态和原交接身份。重复准备、采用、放弃及重启均先检查已有持久决定和当前代际。

---

## 5. Model Context Protocol (MCP) 标准 JSON-RPC 2.0 服务端端点 (MCP Server Endpoints)

Layer-X 按[MCP 主契约](../../docs/design/13-mcp-and-external-agent.md)提供创作、扩展开发、模型协作与世界参与工具。协议基线为 MCP `2026-07-28`，本地进程使用 stdio，独立服务使用 Streamable HTTP。监听地址、端口、身份及操作预算由服务配置声明。

### 5.1 工具发现与授权查询

通过 `server/discover` 和 `tools/list` 返回服务版本、工具与模式，`worldloom_list_capabilities` 返回模型及世界能力目录。`worldloom_query_world` 和 `worldloom_query_entity` 绑定实例、分支、修订、时间、查询执行方式以及实际调用角色，声明触发范围和预算。作者读取获授权项目状态，角色读取允许的观察与知识，模型提供者读取其任务范围内的计算输入。触发结果关联操作、实际回答语境和采用回执。

### 5.2 完整作者流程

提供草稿创建与读取、概念/关系/规则/模型编辑、类定义编译、组合检查、隔离预览、固定发布、实例创建和迁移工具。类定义检查全部父类与 Trait，内容身份覆盖确切依赖及有效定义。发布、注册和实例采用分别返回状态与产物。新世界可从空草稿创建。

协作草稿分支和合并工具保存共同基线及双方差异，语义检查覆盖合并后的规则与依赖，冲突定位到内容、来源及约束。

### 5.3 Agent 扩展开发

缺失能力建立扩展任务，开发 Agent 在获授权工作区提交模型契约、源码和确切依赖，调用构建及测试工具。注册核对实际制品、平台与接口、契约测试和兼容信息，成功后供原草稿选择。开发执行、模型注册和正式世界采用分别检查权限与基线。

### 5.4 模型任务与内容采用

提供模型任务请求、领取、结果提交及变化审核工具。作者按实际变化类别配置内容、法则、模型、绑定及语义配置的自动采用或人工确认。两种方式均完成所需开发、构建测试、注册、预览、兼容与迁移检查，采用前核对活动基线、政策和服务授权，分别记录实际工程及世界结果。

模型和 Agent 可以提出采用政策修改，由作者为该类变化配置自动采用或人工确认。重叠政策按作者显式配置解析继承、覆盖与组合，未声明冲突返回待处理。共同采用边界使用决定前有效政策及真实授权，目标政策实际采用后的后续操作再使用新配置。

提供完整候选读取、政策解析、审核及审核撤回工具。审核保存确切候选、已审阅内容及差异、范围、相关依赖、政策解析、审核时权限依据及有效条件。采用核对当前适用性和采用授权，审核变更与持久采用决定的顺序可核对，重试及恢复关联原操作。定义由[08 号契约](../../docs/design/08-narrative-llm-system.md#10-审核决定与采用边界)拥有，验收按 [EX-POLICY-01 至 11](../../docs/design/30-contrasting-world-specifications.md#12-采用政策与审核决定场景)执行。

从未初始化政策变更类别的运行世界提供首项政策初始化工具，由具有政策管理权限的作者显式确认模型或 Agent 准备的候选。服务核对配置历史、预期状态及当前管理和采用授权，共同保存首项政策与初始化结果，后续修改按已生效政策处理。初始化并发、重试、资格缺项及存档恢复见[初始化契约](../../docs/design/08-narrative-llm-system.md#23-首项政策变更规则的初始化)。

### 5.5 行动、保存与恢复

`worldloom_submit_action` 接收主体、目标、行动类型、参数、时域、有效期、预期修订及业务键，转换为规则裁定所需的意图。结果提供行动身份、阶段、成本、效果及该角色允许取得的原因。操作查询和检查点工具支持失联后的结果核证与世界恢复。

MCP 消息使用 `tools/call`，工具名称与业务参数分别放入 `params.name` 和 `params.arguments`。请求元数据、版本头、结果封装与传输适配见[桥接器工程规约](../07_layer_x_external_lld/07_MCP_EXTERNAL_AGENT_BRIDGE_LLD.md)。

### 5.6 实例协作与世界连接

提供运行状态读取、装载及执行管理、独立推进请求、应用绑定与结果恢复。连接规划、采用、读取和作用提交分别关联两端基线、实际授权、映射与共同操作。正式工具目录及结果由[MCP 主契约](../../docs/design/13-mcp-and-external-agent.md#3-工具目录与语义)拥有。

### 5.7 业务订阅与数据保留操作

提供订阅创建、读取、确认和关闭工具，交付初始及续接范围、授权项、消费阶段、缺口与恢复条件。提供数据保留规划、采用和结果读取工具，交付依赖及能力影响、实际授权、受控副本和各步存储结果。工具复用应用、保存及操作服务，字段由对应模式声明，世界和政策变化继续按其采用流程处理。

---

## 6. 前置/后置条件、错误矩阵与自愈策略 (Pre/Post Conditions & Error Matrix)

| 错误代码 (Spec 28) | 触发前置判定条件 | 发生子系统/算子 | 严重级别 | 系统降级与自愈策略 |
|---|---|---|---|---|
| `ERR_CSP_DESYNC_LIMIT_EXCEEDED` | 客户端预测与服务端坐标误差 $> 1.0\text{m}$ | Layer-X / Replication | P1 (High) | 下发该接收者获准读取的权威基线，客户端清空相应预测缓冲并对齐。 |
| `ERR_SHARD_HANDOFF_TIMEOUT` | 2PC 跨服漫游等待 ACK 超时（$> 500\text{ms}$） | Layer-X / Sharding | P0 (Critical) | 核对持久决定及代际，确认放弃后恢复源端，已决定采用时恢复目标采用，决定未知时保留冻结与原操作。 |
| `ERR_MCP_RATE_LIMIT_EXCEEDED` | 身份或操作类别超出所声明预算 | Layer-X / MCP Server | P2 (Medium) | 返回限流原因和可重试时间。写入重试沿用原业务键，已接纳操作仍可查询实际结果。 |
| `ERR_AOI_QUADTREE_OVERFLOW` | 空间四叉树单叶子节点实体数 $> 64$ | Layer-X / QuadTree | P2 (Medium) | 动态分裂当前叶子节点至下一层级（最大深度限制 8 层）。 |
| `ERR_PROTOCOL_VERSION_MISMATCH` | 客户端握手协议版本与服务端不一致 | Layer-X / Network | P1 (High) | 发送握手拒绝 PDU，并在 100ms 优雅延迟后关闭 TCP 套接字。 |

---

## 7. 测试用例与环境 (Conformance Test Fixtures)

### 7.1 真实 2PC 跨服漫游无损转移与超时回滚夹具 (Test Fixture: 2PC Handoff & Rollback)
- **测试配置**：
  - 启动两个真实 Dedicated Server 分片进程（Shard-1 端口 7777, Shard-2 端口 7778）；
  - 将测试实体从 Shard-1 驱动跨越边界进入 Shard-2；
- **断言门禁**：
  1. 正常漫游时，源代际失效到目标取得可写资格的时间差 $\le 5.0\text{ms}$，全量组件状态无损保持；
  2. 阻断准备响应，在 500ms 后触发决定核对，确认放弃并持久记录后恢复源端，目标释放准备槽位。
  3. 丢失采用响应或重启任一节点，按原交接及持久决定恢复，旧代际写入被拒绝，目标对象、行动及待办采用一次。
  4. 暂时无法读取决定时保持待核对阶段，恢复后依据真实决定继续，逐阶段检查可写归属和完整状态。

### 7.2 真实 1,024 物理客户端并发连接与 60Hz 广播压测 (Test Fixture: 1024 Clients 60Hz Stress)
- **测试配置**：
  - 单服务器节点承载 1,024 个真实物理 TCP/UDP 客户端连接；
  - 2,000 个实体在世界内高速随机移动，触发 QuadTree 差分裁剪与 DeltaBlock 广播；
- **断言门禁**：
  1. 单帧完成全量 1,024 客户端 DeltaBlock 广播封包总耗时严格 $\le 1.0\text{ms}$（单核耗时）；
  2. 单客户端平均下行带宽严格 $\le 95.0\text{KB/s}$（远低于 128KB/s 硬上限）；
  3. 内存常驻占用稳定在 $\le 40.0\text{MB}$，AddressSanitizer 检出内存泄漏恒等于 0 字节。
