# 能力与设计验收矩阵

本表列出设计要求、主契约和验收任务。当前入口见[创作](../AUTHORING.md)与[运行](../RUNTIME.md)。

每条要求的阶段交付、依赖与最终验收阶段由[逐条交付映射](../../engineering_specs/10_qa_and_conformance/delivery-requirements.json)记录。局部交付通过后，完整要求继续保留自己的验收状态和场景。已实现、已验证与作者验收分别关联相应证据。

| 能力 | 世界中的作用 | 主契约 | 设计验收任务 |
|---|---|---|---|
| 共同接口及服务配置 | 固定引用、模式、首批参数、授权判定及操作恢复，分别锁定世界与执行保存配置 | [17 共同服务契约](17-reference-api-and-schema.md#共同服务契约-v1-与配置身份) | EX-API-01 至 10 |
| 通用定义与能力接入 | 按模式构建完整内容，绑定语义配置和确切依赖，通过共同注册与采用流程使用 | [20 定义契约](20-world-meta-model.md#7-可扩展定义的共同契约)、[07 能力声明](07-driver-algorithm-framework.md#21-能力声明与模式) | 18 号实施计划的第一批交付，验证新定义、依赖变化、兼容、失败保护及实例使用 |
| 语义与应用扩展 | 根据独立需求增加概念、过程、模型及结果使用方式 | [01 愿景](01-vision-and-principles.md)、[02 架构](02-five-layer-architecture.md)、[27 符合性](27-world-composition-and-conformance.md) | 按 30 号规格第 6 节完成新语义与应用接入，再验证能力复用 |
| 语义兼容与共同约束 | 按使用方需求检查输入、结果、映射、误差和实际依赖，报告对应范围 | [27 兼容判定](27-world-composition-and-conformance.md#4-使用方的能力需求) | EX-COMPAT-01 至 04、07、09 |
| 应用升级处置 | 按作者配置及接入契约阻止升级、同步迁移、暂缓接入或隔离使用 | [14 升级处置](14-server-and-network.md#7-世界升级与应用兼容处置) | EX-COMPAT-05、06、08 |
| 世界法则与组合 | 作者选择规则、对象、关系和领域模型 | [20 世界元模型](20-world-meta-model.md) | 两种对照世界及 EX-CREATE-01 的第三种世界 |
| MCP 创作与参与 | Agent 通过工具完成作者流程并控制获授权角色 | [13 MCP](13-mcp-and-external-agent.md) | 真实客户端完成草稿、预览、发布、采用和行动 |
| Agent 模型开发 | 缺失能力经开发、构建、测试与注册接回创作 | [07 模型](07-driver-algorithm-framework.md)、[12 世界包](12-mod-plugin-world-package.md) | EX-CREATE-02 |
| 意图与跨步骤任务 | 将原始目标、计划、模型开发、世界采用及交付关联为可恢复工作 | [11 意图与任务](11-command-and-creator-system.md) | EX-GOAL-02、06、08 |
| 目标驱动的持续演化 | 按作者配置观察评估、提出候选或自动执行，协调目标及保留约束 | [08 演化目标](08-narrative-llm-system.md#7-持续演化目标与执行方式) | EX-GOAL-01、05、07 |
| 目标与标准演化 | 识别目标及评价标准的实际变化，按类别采用并分别保存版本与结果 | [08 目标演化](08-narrative-llm-system.md#8-目标与评价标准的演化) | EX-GOAL-03、04、08 |
| 多模型协作 | 各领域模型、生成式心智与其他心智共同求值 | [02 架构](02-five-layer-architecture.md)、[07 模型](07-driver-algorithm-framework.md) | EX-CREATE-02、04、06 |
| 模型组合与联合求解 | 明确模型角色、输入映射、动态依赖、共同约束、收敛及相容替代 | [07 组合与求解](07-driver-algorithm-framework.md#5-模型组合与依赖) | EX-MODEL-01 至 07 |
| 来源解释与对照 | 从实际记录定位条件和结果，在固定基线比较方案 | [16 来源与诊断](16-observability-benchmark-security.md) | EX-MODEL-08、09 |
| 异常范围与恢复 | 分类处理规则拒绝、求值及技术故障，按权限恢复并复验相关约束 | [16 异常恢复](16-observability-benchmark-security.md#4-异常分类与影响范围)、[32 保存](32-world-runtime-persistence-contract.md) | EX-MODEL-04、06、10 |
| 生成与持续补全 | 创作、角色、叙事及人物/地区/事件生成进入对应采用流程 | [08 生成采用](08-narrative-llm-system.md) | EX-CREATE-01、03 至 07 |
| 变化采用政策 | 作者按实际变化类别设置自动采用与人工确认，协调复合变化的采用边界 | [08 变化采用](08-narrative-llm-system.md) | EX-CREATE-03、09 及 EX-EVOLVE-01 至 07 |
| 政策解析与自身演化 | 作者配置政策继承、覆盖及组合，模型或 Agent 提出的政策变化按当前政策和授权采用 | [08 政策配置](08-narrative-llm-system.md#21-政策匹配继承与组合) | EX-POLICY-01 至 04、10 |
| 首项政策初始化 | 从未初始化的类别由有权作者显式确认，保留实际状态、内容及共同采用结果 | [08 初始化](08-narrative-llm-system.md#23-首项政策变更规则的初始化) | EX-POLICY-10、11 |
| 审核决定与实际采用 | 决定绑定确切内容、范围和条件，撤回、采用及恢复按实际顺序核对 | [08 审核决定](08-narrative-llm-system.md#10-审核决定与采用边界) | EX-POLICY-05 至 09 |
| 法则与模型演化 | 按类别政策改变定义、模型、绑定及语义配置，保留源与目标的关系 | [08 变化采用](08-narrative-llm-system.md)、[07 模型](07-driver-algorithm-framework.md) | EX-EVOLVE-01 至 07，覆盖自动采用、人工确认、复合变化、构建及恢复 |
| 定义身份与继承 | 确切依赖、完整约束与内容标识共同绑定类版本 | [04 类定义](04-world-class-evolution.md) | EX-CREATE-08 |
| 身份与角色 | 身体变化后继续处理主体身份、资源和义务 | [22 角色与知识](22-epistemic-knowledge-model.md) | 对照世界的转世、分身和唯一物件 |
| 行动与裁定 | 按条件、成本、阶段和冲突政策采用行动结果 | [24 规则与裁定](24-rule-constraint-authority-model.md) | 维修、仪式、资源竞争、EX-CREATE-04 |
| 时间与历史 | 按时间域推进事件，保存经历并表达分支变化 | [21 时间与因果](21-time-causality-model.md) | 洞天倍率、截止与恢复、EX-CREATE-06 |
| 感知与表达 | 按观察者能力取得信息并在所选媒介呈现 | [10 感知](10-sensory-layer.md)、[29 表现](29-presentation-interaction-and-immersion.md) | 多观察者、画风替换、EX-CREATE-05 |
| 具象化与远端演化 | 改变表示时继续处理身份、资源和待办因果 | [23 具象化](23-materialization-consistency-model.md) | 离开与返回、远端交付与誓约、EX-CREATE-06 |
| 世界创作与采用 | 创建、编辑、预览、固定发布和采用定义 | [12 世界包](12-mod-plugin-world-package.md) | 六项作者任务、EX-CREATE-01、02、09 |
| 实例承载与持续运行 | 区分服务阶段、世界时间和应用会话，按作者政策推进及恢复 | [14 服务](14-server-and-network.md)、[20 元模型](20-world-meta-model.md) | EX-SERVICE-01、03 |
| 多作者与多应用协作 | 按共同基线合并草稿，为同一实例交付各自授权视图 | [12 协作创作](12-mod-plugin-world-package.md#8-多人及-agent-协作创作)、[14 应用协作](14-server-and-network.md#3-多应用与参与者协作) | EX-SERVICE-01、02 |
| 查询触发与结果边界 | 按作者配置触发推进与补全，分类采用并关联实际回答语境 | [23 查询执行](23-materialization-consistency-model.md#9-查询执行与变化触发) | EX-SERVICE-04 至 06 |
| 显式世界连接 | 两端确认作用、语义和时间映射，核对在途资源及恢复 | [14 世界连接](14-server-and-network.md#4-世界独立与连接定义)、[21 跨域语义](21-time-causality-model.md#5-身份跨越时间与空间) | EX-SERVICE-07 至 09 |
| 分支创建与成果采用 | 作者配置目标政策，固定来源及过程接续，按完整语义候选采用成果 | [21 分支契约](21-time-causality-model.md#8-分支创建政策与执行语境) | EX-BRANCH-01 至 07 |
| 外部输入与来源 | 按明确连接读取及映射实际数据，保存来源、时间、修订及采用结果 | [26 外部输入](26-protocol-normative-specification.md#5-外部输入时间与来源) | EX-EXTERNAL-01、02、05 |
| 外部实际执行 | 世界许可与外部授权分别核对，执行、结果采用及补偿按真实阶段恢复 | [26 实际执行](26-protocol-normative-specification.md#6-实际执行与世界结果) | EX-EXTERNAL-03 至 08 |
| 多来源控制与交接 | 作者配置独占、协作及优先方式，绑定真实来源并按实际阶段交接 | [22 控制契约](22-epistemic-knowledge-model.md#7-多来源控制与交接) | EX-CONTROL-01 至 05 |
| 资源预算与用量 | 以真实来源核对父子额度、并发预留、共享工作和结算责任 | [11 资源预算](11-command-and-creator-system.md#7-资源预算预留与结算) | EX-BUDGET-01 至 05 |
| 计算及产物复用 | 检查完整输入、当前视图、目标采用及实际许可和用途 | [07 计算复用](07-driver-algorithm-framework.md#8-计算缓存与跨语境复用)、[12 内容复用](12-mod-plugin-world-package.md#9-内容与能力的交付复用) | EX-REUSE-01 至 05 |
| 保存与恢复 | 恢复世界、行动、生成任务、审核及已采用结果 | [32 持久化](32-world-runtime-persistence-contract.md)、[08 生成采用](08-narrative-llm-system.md) | 两个对照世界及 EX-CREATE-07 |
| 订阅交付与消费恢复 | 按用途选择事件、状态或二者，保存快照续接和处理及播放进度 | [14 订阅](14-server-and-network.md#8-订阅交付与消费进度)、[29 消费](29-presentation-interaction-and-immersion.md#7-持久消费与播放恢复) | EX-DELIVERY-01 至 08 |
| 数据保留与实际处置 | 先解决依赖，再按作者政策归档、摘要或删除，交付实际副本及历史能力 | [32 数据生命周期](32-world-runtime-persistence-contract.md#数据保留归档与删除)、[16 来源](16-observability-benchmark-security.md#6-记录保存与运行度量) | EX-RETENTION-01 至 08 |
| 运行学习与自适应 | 在作者允许状态、数据及范围内更新，衔接保存、分支、模型替换和派生影响 | [07 学习契约](07-driver-algorithm-framework.md#9-运行中的学习与自适应) | EX-LEARN-01 至 07 |
| 执行环境与故障边界 | 按实际运行器、权限和隔离能力接入，恢复及备选保持声明语义 | [07 执行契约](07-driver-algorithm-framework.md#10-执行环境与故障边界) | EX-EXEC-01 至 05 |
| 历史设定、补全与重算 | 分别解释世界时间和记录边界，按作者配置采用说明、当前后果及重算 | [21 历史契约](21-time-causality-model.md#10-历史内容的时间与来源) | EX-HISTORY-01 至 08 |
| 组合查询与分页 | 声明固定或变化边界、当前视图、续读及覆盖 | [23 读取契约](23-materialization-consistency-model.md#10-组合查询与分页读取) | EX-QUERY-01 至 05 |
| 对象生命周期及关系事实 | 共同处理身份、资源、关系和持续依赖，拓扑投影保留精确映射 | [20 生命周期](20-world-meta-model.md#10-对象生命周期与依赖处置)、[25 关系投影](25-unified-world-graph-model.md#关系事实与查询投影) | EX-LIFECYCLE-01 至 03 |
| 完整采用及阶段反馈 | 区分仲裁、世界结果和保存，按完整约束及真实阶段交付 | [24 规则](24-rule-constraint-authority-model.md)、[22 行动](22-epistemic-knowledge-model.md) | EX-COMMIT-01 至 03 |

各场景输入、条件和预期结果由[30 号规格](30-contrasting-world-specifications.md)维护。

## 实施与证据索引

[交付配置](../../engineering_specs/10_qa_and_conformance/delivery-plan.json)维护里程碑、接口目标和负载定义。工具根据设计条款、设计决定、场景、公开头文件和交付映射在内存中建立关联。

实现、验证与作者验收分别登记。工具 `python tools/check_delivery.py` 按当前来源读取映射。
