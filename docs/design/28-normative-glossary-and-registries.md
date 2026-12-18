# 28. 规范术语与编号注册表

本文统一概念与主文档，具体语义由所列主文档拥有。接口类型和错误码见[开发参考](../api/reference.md)。

## 1. 规范用语与状态

“必须/不得”表示契约义务；“应”表示默认建议，偏离需解释；“可”表示允许选择。整体范围与先后关系见[00 总览](00-README.md)。

定义与实现导航见[19 矩阵](19-engine-function-matrix.md)。

## 2. 核心术语

| 术语 | DS3 含义 | 主文档 |
|---|---|---|
| WorldLoom | 通用世界构建与演化平台，贯通构建、运行、参与、积累与能力扩展 | [01](01-vision-and-principles.md)、[02](02-five-layer-architecture.md) |
| 应用 Application | 按自身用途选择世界能力、交互及表现的使用方 | [02](02-five-layer-architecture.md)、[29](29-presentation-interaction-and-immersion.md) |
| 世界定义 WorldDefinition | 可版本化的概念、过程、法则、模型及创作与演化政策组合 | [20](20-world-meta-model.md) |
| 世界实例 WorldInstance | 锁定定义之下具有当前状态和历史的运行实例 | [20](20-world-meta-model.md) |
| 世界服务 WorldService | 承载实例、组织计算、采用、访问及恢复的服务 | [14](14-server-and-network.md) |
| 应用绑定 ApplicationBinding | 应用对指定实例及分支的用途、角色、视图、操作与交付配置 | [14](14-server-and-network.md) |
| 业务订阅 Subscription | 绑定应用、实例及分支、视图、交付模式、起始边界和恢复要求的持续交付关系 | [14](14-server-and-network.md#8-订阅交付与消费进度) |
| 持久消费游标 ConsumptionCursor | 在确切订阅及流语境内记录已处理范围、空洞和确认阶段的恢复位置 | [14](14-server-and-network.md#9-断线窗口与慢接收者) |
| 播放进度 PlaybackProgress | 按接收者、交付项及媒介用途保存的实际播放阶段和恢复位置 | [29](29-presentation-interaction-and-immersion.md#7-持久消费与播放恢复) |
| 数据保留政策 DataRetentionPolicy | 作者按数据用途声明保留、归档、摘要、删除及所需能力的配置 | [32](32-world-runtime-persistence-contract.md#数据保留归档与删除) |
| 数据处置计划 DataRetentionPlan | 固定政策、范围、授权、依赖、副本、能力影响和实际执行步骤的计划 | [32](32-world-runtime-persistence-contract.md#数据保留归档与删除) |
| 控制政策 ControlPolicy | 作者声明的控制来源、作用范围、独占协作或优先方式、冲突及交接条件 | [22](22-epistemic-knowledge-model.md#7-多来源控制与交接) |
| 控制绑定 ControlBinding | 关联主体、实际来源、可提交范围、政策、有效修订及授权的记录 | [22](22-epistemic-knowledge-model.md#7-多来源控制与交接) |
| 资源预算 ResourceBudget | 绑定真实来源、计量及派生方式、范围、额度和当前授权的预算记录 | [11](11-command-and-creator-system.md#7-资源预算预留与结算) |
| 资源预留 ResourceReservation | 为实际步骤及操作保留额度并关联来源、有效期和结算的记录 | [11](11-command-and-creator-system.md#7-资源预算预留与结算) |
| 资源用量 ResourceUsage | 有实际执行及计量来源、单位、消耗身份和结算关联的用量记录 | [11](11-command-and-creator-system.md#7-资源预算预留与结算) |
| 计算复用 ComputationReuse | 在完整语义输入、有效依赖和用途授权条件下复用实际计算结果的过程 | [07](07-driver-algorithm-framework.md#8-计算缓存与跨语境复用) |
| 运行政策 RuntimePolicy | 按时域、过程或范围声明推进触发、时间映射、预算及中断恢复的配置 | [14](14-server-and-network.md) |
| 查询触发政策 QueryTriggerPolicy | 作者配置的查询推进、细化和补全许可及其范围与预算 | [23](23-materialization-consistency-model.md) |
| 世界连接 WorldConnection | 两端明确采用作用范围、语义映射及交接责任的连接 | [14](14-server-and-network.md) |
| 跨世界操作 ConnectionOperation | 关联两端语境、共同身份、采用阶段、归属及回执的操作 | [14](14-server-and-network.md) |
| 分支创建政策 BranchCreationPolicy | 作者配置的新分支用途、固定来源、目标定义与政策及过程接续方式 | [21](21-time-causality-model.md#8-分支创建政策与执行语境) |
| 分支成果计划 BranchAdoptionPlan | 固定源与目标、采纳方式、映射、完整语义候选和采用条件的计划 | [21](21-time-causality-model.md#9-成果采用计划与共同约束) |
| 外部系统连接 ExternalConnection | 世界语境与外部数据及实际操作之间的用途、映射、授权和恢复配置 | [26](26-protocol-normative-specification.md#4-外部系统连接) |
| 外部输入 ExternalInputRecord | 保留原始来源、消息身份、载荷、时间、映射及采用关联的记录 | [26](26-protocol-normative-specification.md#5-外部输入时间与来源) |
| 外部执行操作 ExternalOperation | 关联世界意图、独立外部授权、稳定业务身份、实际尝试及回执的操作 | [26](26-protocol-normative-specification.md#6-实际执行与世界结果) |
| 协作草稿分支 DraftBranch | 从固定草稿修订继续编辑并按共同基线合并的作者产物 | [12](12-mod-plugin-world-package.md) |
| 规则配置 RuleProfile | 世界启用的规则、模型及其参数与组合政策 | [12](12-mod-plugin-world-package.md)、[24](24-rule-constraint-authority-model.md) |
| 对象 Object / Entity | 可被世界引用的对象，不要求具有身体或空间位置 | [20](20-world-meta-model.md) |
| 技术句柄 Handle | 在运行范围中定位对象数据 | [20](20-world-meta-model.md) |
| 持久身份 Identity | 在约定变化中延续的世界标识 | [20](20-world-meta-model.md) |
| 主体 / 灵魂 / 化身 | 可选领域身份及其控制、体现关系，不能互相默认等同 | [20](20-world-meta-model.md) |
| 关系 Relation | 有类型、端点角色、作用范围和生命周期的联系 | [20](20-world-meta-model.md) |
| 关系投影 RelationProjection | 按确切事实映射、修订和覆盖生成的拓扑或查询表示 | [25](25-unified-world-graph-model.md#关系事实与查询投影) |
| 生命周期操作 LifecycleOperation | 声明对象退役、替换、合并或拆分及持续依赖处置的操作 | [20](20-world-meta-model.md#10-对象生命周期与依赖处置) |
| 世界真值 World Truth | 在世界、分支、状态修订及语义配置下由相应模型解释的状态与命题 | [20](20-world-meta-model.md) |
| 历史事件 Event | 在所属历史中已采用的变化或发生记录 | [21](21-time-causality-model.md) |
| 义务 Commitment | 持续有效的主体、触发条件、期限和后果关系 | [20](20-world-meta-model.md)、[22](22-epistemic-knowledge-model.md) |
| 状态修订 Revision | 分支内按采用顺序记录的状态边界，与世界时间分别解释 | [21](21-time-causality-model.md) |
| 定义发布 DefinitionRelease | 锁定定义内容、语义配置及确切依赖的不可变版本 | [12](12-mod-plugin-world-package.md)、[20](20-world-meta-model.md) |
| 模型注册 ModelRegistration | 将经检查的模型及确切制品登记为可选择能力的操作 | [07](07-driver-algorithm-framework.md) |
| 状态采用 StateAdoption | 按声明边界和政策形成实例中的实际变化 | [20](20-world-meta-model.md)、[24](24-rule-constraint-authority-model.md) |
| 结果交付 ResultDelivery | 按用途和授权向接收者提供操作阶段、产物或世界反馈 | [26](26-protocol-normative-specification.md) |
| 持久保存 Persistence | 保存对应采用边界、恢复所需状态及其确认结果 | [32](32-world-runtime-persistence-contract.md) |
| 时间域 TimeDomain | 时间单位、顺序、推进与跨域映射的模型 | [21](21-time-causality-model.md) |
| 历史内容 HistoricalContent | 具有发生或适用时间、实际来源、解释配置及记录和采用边界的内容 | [21](21-time-causality-model.md#10-历史内容的时间与来源) |
| 历史变更计划 HistoryChangePlan | 固定源与目标、补全或重算方式、完整后果、保留项及采用条件的计划 | [21](21-time-causality-model.md#11-历史补全的后果与采用) |
| 查询读取语境 QueryReadContext | 绑定查询输入、记录和时间边界、视图、结果方式及续读条件的语境 | [23](23-materialization-consistency-model.md#10-组合查询与分页读取) |
| 运行时间 WallTime | 机器用于等待与计算预算的时间 | [21](21-time-causality-model.md) |
| 因果依赖 CausalDependency | 事件/状态采用实际依赖的原因和条件 | [21](21-time-causality-model.md) |
| 分支 Branch | 从指定历史上下文独立演化的未来 | [21](21-time-causality-model.md) |
| 迁移 Migration | 在明确边界采用新定义或语义映射的过程 | [12](12-mod-plugin-world-package.md) |
| 意图 Intent | 主体提交给世界裁定的行动建议 | [22](22-epistemic-knowledge-model.md) |
| 行动 Action | 有稳定身份、阶段、成本、效果和终态的行为 | [22](22-epistemic-knowledge-model.md) |
| 候选效果 CandidateEffect | 尚未经共同裁定与发布的变化 | [24](24-rule-constraint-authority-model.md) |
| 结算 Settlement | 在声明边界内按所选配置求值、组合及采用结果的过程 | [24](24-rule-constraint-authority-model.md) |
| 反应轮次 ReactionRound | 原子反应参考配置中读取本轮候选状态、裁定效果并形成下一轮的阶段 | [24](24-rule-constraint-authority-model.md) |
| WorldAbility | 世界法则允许主体做什么及其条件 | [24](24-rule-constraint-authority-model.md) |
| ServiceCapability | 运行环境提供的模型和查询能力 | [24](24-rule-constraint-authority-model.md) |
| PermissionCapability | 某参与者允许提出/采用的操作范围 | [24](24-rule-constraint-authority-model.md) |
| Observation / Belief / Assertion | 观察、主体相信的内容、主体表达，分别保留语境和来源 | [22](22-epistemic-knowledge-model.md) |
| NarrationMode | 角色、玩家、全知、假设、作者提案等输出模式 | [22](22-epistemic-knowledge-model.md) |
| Materialization | 按查询需求调整表示及计算的过程 | [23](23-materialization-consistency-model.md) |
| 保留查询集 Q | 抽象与细化必须保持的可回答问题及其精度 | [23](23-materialization-consistency-model.md) |
| 因果残留 | 摘要之外仍需保留的身份、义务、来源和待办 | [23](23-materialization-consistency-model.md) |
| 状态等价 / 观察等价 / 历史等价 | 分别比较指定状态、可得信息与记录序列，不能相互替代 | [03](03-kernel-world-algebra.md)、[21](21-time-causality-model.md) |
| 世界包 WorldPackage | 带依赖、版本和语义表面的可组合定义集合 | [12](12-mod-plugin-world-package.md) |
| 模型契约 ModelContract | 模型能力、状态、依赖、时间、预算和采用语义 | [07](07-driver-algorithm-framework.md) |
| 运行学习契约 LearningContract | 作者声明的可变状态、数据用途、方法、范围、检查及生效边界 | [07](07-driver-algorithm-framework.md#9-运行中的学习与自适应) |
| 学习状态 LearningState | 在确切模型和世界语境下按运行契约更新并具有独立修订的状态 | [07](07-driver-algorithm-framework.md#9-运行中的学习与自适应) |
| 执行配置 ExecutionProfile | 绑定制品、运行器、实际权限、资源和故障隔离及恢复范围的配置 | [07](07-driver-algorithm-framework.md#10-执行环境与故障边界) |
| 模型任务 ModelTask | 绑定范围、模型版本、输入上下文和有效期的计算任务 | [07](07-driver-algorithm-framework.md)、[13](13-mcp-and-external-agent.md) |
| 模型组合 ModelComposition | 模型按语义量、查询或过程声明的角色、映射、依赖及组合方式 | [07](07-driver-algorithm-framework.md) |
| 联合求解 CoupledEvaluation | 在共同问题和输入边界下求解相互依赖结果，并检查联合条件的过程 | [07](07-driver-algorithm-framework.md) |
| 求值组 EvaluationGroup | 关联中间结果、共同约束、求解配置及采用边界的一组工作 | [07](07-driver-algorithm-framework.md) |
| 结果解释 ResultExplanation | 从实际输入、规则、求值及采用记录生成的授权原因视图 | [16](16-observability-benchmark-security.md) |
| 模型报告 ModelReport | 模型交付并关联其输入输出的说明或判定，按其声明用途检查和使用 | [07](07-driver-algorithm-framework.md)、[16](16-observability-benchmark-security.md) |
| 对照预览 ComparativePreview | 固定来源边界并列明差异，在隔离语境比较指定查询的过程 | [16](16-observability-benchmark-security.md) |
| 恢复计划 RecoveryPlan | 关联异常、真实阶段、保留项、执行权限、步骤和恢复后查询的产物 | [16](16-observability-benchmark-security.md) |
| 创作意图 CreationIntent | 发起方希望构建、修改或获得的目标、约束和所需产物及其来源 | [11](11-command-and-creator-system.md) |
| 任务计划 TaskPlan | 关联有效目标、标准、步骤、依赖、执行角色、产物和停止条件的计划 | [11](11-command-and-creator-system.md) |
| 完成判据 EvaluationSpec | 声明产物或查询、目标语境、时段、容差、评价能力和判断责任的标准 | [11](11-command-and-creator-system.md) |
| 目标评价 EvaluationResult | 绑定目标及标准版本、实际输入、覆盖范围、评价者和依据的结果 | [11](11-command-and-creator-system.md) |
| 演化目标 EvolutionObjective | 作者配置的观察、追求或维持条件及其范围、执行方式、评价和采用政策 | [08](08-narrative-llm-system.md) |
| 能力需求 CapabilityRequirement | 使用方需要的语义、输入、结果、精度、阶段、允许副作用及演进条件 | [27](27-world-composition-and-conformance.md) |
| 兼容报告 CompatibilityReport | 绑定需求、提供方、配置、映射、检查依据、判定及适用范围的结果 | [27](27-world-composition-and-conformance.md) |
| 符合性配置 ConformanceProfile | 选用的平台契约、世界语义、执行方式、保留查询及验收任务组合 | [27](27-world-composition-and-conformance.md) |
| 服务能力配置 ServiceProfile | 锁定共同契约、实际工具模式、语义与执行及保存配置、授权绑定、额度和完成条件 | [17](17-reference-api-and-schema.md#共同服务契约-v1-与配置身份) |
| 授权判定 AuthorizationDecision | 绑定真实主体、权限请求、来源修订、范围、阶段及核验依据的允许、拒绝或暂无法核对结果 | [17](17-reference-api-and-schema.md#授权适配与采用顺序) |
| 操作快照 OperationSnapshot | 保存操作修订、执行状态、取消请求、产物、采用和保存事实及恢复关联 | [17](17-reference-api-and-schema.md#操作状态采用与保存) |
| 升级处置 UpgradeDisposition | 世界升级时按应用或能力配置的阻止、同步迁移、暂缓接入或隔离使用方式 | [14](14-server-and-network.md) |
| 变化候选 ChangeCandidate | 关联输入基线、实际差异、来源、类别及采用计划的提案 | [08](08-narrative-llm-system.md) |
| 补全候选 GenerationCandidate | 尚待检查、审核或采用的新人物、地点、事件等内容 | [08](08-narrative-llm-system.md) |
| 变化采用政策 AdoptionPolicy | 作者按变化类别配置的采用方式、识别条件、范围、约束、预算及迁移要求 | [08](08-narrative-llm-system.md) |
| 政策解析结果 PolicyResolution | 绑定实际候选、类别、范围及配置版本的政策来源、继承覆盖、组合条件和冲突 | [08](08-narrative-llm-system.md#21-政策匹配继承与组合) |
| 审核决定 ReviewDecision | 绑定确切候选、已审阅内容、范围、依赖、审核权限和有效条件的决定记录 | [08](08-narrative-llm-system.md#10-审核决定与采用边界) |
| 运行求值 RuntimeEvaluation | 在已采用定义、模型及规则下计算状态、查询或过程结果 | [07](07-driver-algorithm-framework.md)、[24](24-rule-constraint-authority-model.md) |
| 演化提案 EvolutionProposal | 改变内容、法则、模型、绑定或语义配置的候选及其采用计划 | [08](08-narrative-llm-system.md) |
| 扩展任务 ExtensionTask | Agent 开发、构建、测试及提交注册所需模型的工程任务 | [07](07-driver-algorithm-framework.md)、[13](13-mcp-and-external-agent.md) |
| 表现映射 PresentationBinding | 语义对象/事件到宿主交互与资产的对应 | [29](29-presentation-interaction-and-immersion.md) |

## 4. 要求编号与唯一所有者

| 编号范围 | 所有者 | 内容 |
|---|---|---|
| DS3-CORE-01 至 DS3-CORE-06 | [01](01-vision-and-principles.md) | 产品边界与原则 |
| DS3-ARCH-01 至 DS3-ARCH-05 | [02](02-five-layer-architecture.md) | 架构职责与交互 |
| DS3-CLASS-01 至 DS3-CLASS-03 | [04](04-world-class-evolution.md) | 继承、确切依赖与内容身份 |
| DS3-MODEL-01 至 DS3-MODEL-16 | [07](07-driver-algorithm-framework.md) | 模型分工、组合、开发、采用、复用、运行学习及执行边界 |
| DS3-GEN-01 至 DS3-GEN-20 | [08](08-narrative-llm-system.md) | 生成、演化、政策初始化、解析与审核采用 |
| DS3-FLOW-01 至 DS3-FLOW-09 | [11](11-command-and-creator-system.md) | 意图、任务、评价、接续及实际资源预算 |
| DS3-MCP-01 至 DS3-MCP-10 | [13](13-mcp-and-external-agent.md) | MCP 创作、扩展开发与世界参与 |
| DS3-SERV-01 至 DS3-SERV-13 | [14](14-server-and-network.md) | 实例承载、应用协作、连接、升级处置及订阅恢复 |
| DS3-OBS-01 至 DS3-OBS-06 | [16](16-observability-benchmark-security.md) | 实际来源、对照、异常及恢复 |
| DS3-API-01 至 DS3-API-07 | [17](17-reference-api-and-schema.md) | 共同模式、引用、规范化、工具、授权及操作恢复 |
| DS3-WORLD-01 至 DS3-WORLD-10 | [20](20-world-meta-model.md) | 定义、身份、真值、空间、实例关系及对象生命周期 |
| DS3-RULE-01 至 DS3-RULE-09 | [24](24-rule-constraint-authority-model.md) | 规则、组合和结算 |
| DS3-TIME-01 至 DS3-TIME-15 | [21](21-time-causality-model.md) | 时间、历史设定及补全、重算、分支创建与成果采用 |
| DS3-EXT-01 至 DS3-EXT-08 | [26](26-protocol-normative-specification.md) | 外部连接、输入、实际执行与结果恢复 |
| DS3-PACK-01 至 DS3-PACK-10 | [12](12-mod-plugin-world-package.md) | 包、创作、多人协作及交付复用 |
| DS3-MAT-01 至 DS3-MAT-10 | [23](23-materialization-consistency-model.md) | 表示、因果保留、查询触发及读取边界 |
| DS3-ACTOR-01 至 DS3-ACTOR-12 | [22](22-epistemic-knowledge-model.md) | 心智、行动、知识及控制交接 |
| DS3-PRES-01 至 DS3-PRES-09 | [29](29-presentation-interaction-and-immersion.md) | 表现、交互、持久消费与播放恢复 |
| DS3-DATA-01 至 DS3-DATA-05 | [32](32-world-runtime-persistence-contract.md) | 数据保留、依赖处置、归档、删除及历史能力 |
| DS3-CONF-01 至 DS3-CONF-11 | [27](27-world-composition-and-conformance.md) | 世界组合、能力需求、语义兼容与符合性 |

`DS3-DEC-01` 至 `DS3-DEC-34` 是[设计决策](31-design-decisions.md)，`EX-CREATE`、`EX-EVOLVE`、`EX-SERVICE`、`EX-MODEL`、`EX-GOAL`、`EX-COMPAT`、`EX-POLICY`、`EX-BRANCH`、`EX-EXTERNAL`、`EX-CONTROL`、`EX-BUDGET`、`EX-REUSE`、`EX-DELIVERY`、`EX-RETENTION`、`EX-LEARN`、`EX-EXEC`、`EX-HISTORY`、`EX-QUERY`、`EX-LIFECYCLE`、`EX-COMMIT` 与 `EX-API` 是[验证场景](30-contrasting-world-specifications.md)。A01–A12、I/D/Q 与 WorldLoom-SPEC 是现有工程规约标识。
