# WorldLoom 设计决策

以下是 WorldLoom 的产品技术决策，当前实现边界见[兼容说明](../COMPATIBILITY.md)，设计任务见[能力与验收矩阵](19-engine-function-matrix.md)。

### DS3-DEC-01 · 通用世界构建与演化平台

WorldLoom 贯通世界的概念表达、构建、运行、推演、观察、参与及持续演化。应用依据用途选择其世界能力、交互与表现，游戏作为一种应用接入平台。

平台维护可扩展的语义和模型契约，以及完整的创作、演化与应用集成流程。参考实现的模块、领域和部署配置各有其适用范围。落点见[01](01-vision-and-principles.md)、[02](02-five-layer-architecture.md)和[29](29-presentation-interaction-and-immersion.md)。

### DS3-DEC-02 · 四级扩展替代单一配置万能化

选择：参数/模板、规则组合、模型扩展、核心语义扩展分级。

理由与代价：常见创作简单，复杂法则有明确入口；必须维护能力目录、诊断和扩展兼容政策。落点：[12](12-mod-plugin-world-package.md)、[20](20-world-meta-model.md)。

### DS3-DEC-03 · 数据组合与运行规则裁定独立

定义覆盖保留来源，效果按所选组合、例外及不变量处理。求值配置声明候选、依赖、验证、采用边界、终止及误差条件，原子反应配置提供有界轮次和本次整体失败政策。

原子反应参考配置借鉴 SCXML 的分阶段语义，定义组合借鉴 OpenUSD 的来源组织。其他配置声明相应的执行与组合契约，作者通过诊断理解结果。[规则契约](24-rule-constraint-authority-model.md) · [SCXML](https://www.w3.org/TR/2015/REC-scxml-20150901/) · [OpenUSD](https://openusd.org/release/intro.html)

### DS3-DEC-04 · 发布、时空与身份分别建模

状态修订按分支内的采用顺序记录，世界时域和空间查询由配置解释，技术句柄、主体及身体按各自语义关联。

理由与代价：允许洞天、传送、转世和体素模型，需维护跨域映射、唯一归属和历史语境。落点：[20](20-world-meta-model.md)、[21](21-time-causality-model.md)。

### DS3-DEC-05 · 时间化真值与分视角表达

世界声明命题及历史的解释模型，观察、信念、声称和作者提案分别保留来源与语境。现有经典状态配置作为一种参考实现，其他解释模型通过相应语义扩展接入。

理由与代价：支持误解、神秘感和不可靠叙述，同时要维护来源与上下文。落点：[20](20-world-meta-model.md)、[22](22-epistemic-knowledge-model.md)。

### DS3-DEC-06 · 四轴具象化与查询/因果保留

选择：表示、精度、时间分辨率、观察需求独立。身份、承诺和关键查询指定精确/近似政策；守恒属于有边界与源汇的可选法则。

理由与代价：不再假定所有世界可降为同一宏观方程；需要摘要模型和残留，必要时保留个体或拒绝降级。落点：[05](05-world-materialization.md)、[23](23-materialization-consistency-model.md)。

### DS3-DEC-07 · 调度、随机和还原目标分别声明

选择：允许事件/回合/多频模型；影响语义的预算与外部结果可解释。历史结果恢复、同配置重演、跨配置语义比较分别验收。

理由与代价：机器负载不能隐式改变世界法则；需记录选择并维护适用的模型条件。落点：[06](06-runtime-scheduler.md)、[21](21-time-causality-model.md)、[24](24-rule-constraint-authority-model.md)。

### DS3-DEC-08 · 行动独立于心智

选择：玩家、机器人和生成式心智共用行动阶段与结果。目标、记忆和感知可替换；持续义务不完全依赖短期记忆。

理由与代价：[Generative Agents](https://arxiv.org/html/2304.03442v2)提供记忆、反思与计划组织的参考。行动、成本和清理需要独立设计。落点：[22](22-epistemic-knowledge-model.md)。

### DS3-DEC-09 · 版本不可变，采纳有领域语义

选择：锁定定义及依赖；迁移处理正在进行的行动和义务。分支采纳采用选择未来、导入定义或重新提交行动三种方式；每次采纳检查目标基线、身份、资源和义务冲突。

理由与代价：[SemVer](https://semver.org/)依据公共 API；玩法兼容由领域规则和存档契约判定，需保留已安装定义和恢复窗口，承担版本演化与存档成本。落点：[12](12-mod-plugin-world-package.md)、[21](21-time-causality-model.md)。

### DS3-DEC-10 · 作者全过程成为设计契约

选择：世界骨架、规则卡、诊断、局部预览、固定版本和迁移形成完整流程；自然语言只是入口之一。

理由与代价：借鉴 [ink 的作者和宿主连接方式](https://github.com/inkle/ink/blob/master/Documentation/WritingWithInk.md)，但 WorldLoom 仍需自己的语义工具，不能用生成字段代替缺失的模型。落点：[11](11-command-and-creator-system.md)、[12](12-mod-plugin-world-package.md)。

### DS3-DEC-11 · 风格可替换，交互几何由规则拥有

选择：世界采用结果后由表现映射到视听交互；纯画风替换保持语义，体素挖掘等改变空间的动作进入世界模型。

理由与代价：[Slater 2009](https://pmc.ncbi.nlm.nih.gov/articles/PMC2781884/)启发行动回应和情境可信问题，但不提供跨画风统一量表；各宿主仍要做反馈与体验验证。落点：[29](29-presentation-interaction-and-immersion.md)。

### DS3-DEC-12 · 用独立创作与应用需求检验通用性

验收引入独立提出的概念体系、法则、模型和应用需求，记录从意图到构建、运行、持续演化与结果使用的全过程。场景按语义变化选择，工作负载由使用方提供。

新增需求分别验证定义组合、模型开发和基本语义扩展的实际路径，并检查应用能否理解与使用结果。规模与性能按相应工作负载测量。落点见[19](19-engine-function-matrix.md)、[27](27-world-composition-and-conformance.md)和[30](30-contrasting-world-specifications.md)。

### DS3-DEC-13 · MCP 贯通创作与世界参与

MCP 提供能力发现、概念与规则编辑、诊断、预览、发布、创建或迁移，以及角色观察与行动。Agent 和编辑器共用作者服务。角色查询按其观察范围返回，作者与模型计算使用各自的权限。正式采用结果可按原业务键查询和恢复。落点见[11](11-command-and-creator-system.md)、[12](12-mod-plugin-world-package.md)和[13](13-mcp-and-external-agent.md)。

### DS3-DEC-14 · 生成式 AI 与各领域模型共同工作

生成式 AI 参与作者创作、角色行为、叙事及持续补全与演化。物理、生态、社会、感知、心智和表现等模型按世界定义负责对应功能，结果通过明确依赖和共同采用边界协作。世界可为不同角色选择不同心智。落点见[02](02-five-layer-architecture.md)、[07](07-driver-algorithm-framework.md)和[08](08-narrative-llm-system.md)。

组合进一步声明求值、贡献、联合求解、检查和备选执行等角色，耦合计算按明确的方法、预算、误差与共同约束形成结果。作者通过实际输入、规则、模型及采用记录理解原因，并在固定基线上对照方案。异常恢复核对实际阶段、权限和保留项。落点见[模型组合](07-driver-algorithm-framework.md#5-模型组合与依赖)和[诊断恢复](16-observability-benchmark-security.md)。

### DS3-DEC-15 · 作者按类别配置变化采用

作者为变化类别声明自动采用或人工确认、作用范围、负责能力、约束及预算。适用类别依据模式与实际差异确定，复合变化协调各项政策和采用边界。政策、候选、审核及实际结果随世界保存。落点见[08](08-narrative-llm-system.md)和[20](20-world-meta-model.md)。

### DS3-DEC-16 · Agent 完成缺失模型的开发与接入

MCP 创作遇到缺失能力时，Agent 继续建立模型契约、开发源码、固定依赖、构建、测试和注册，再将确切制品接回原草稿进行预览与采用。扩展等级决定工程产物和兼容要求，作者通过描述目标和审阅结果完成创作。开发任务与运行世界分别管理权限、数据和采用边界。落点见[07](07-driver-algorithm-framework.md)、[12](12-mod-plugin-world-package.md)和[13](13-mcp-and-external-agent.md)。

### DS3-DEC-17 · WorldLoom 名称与公共接口命名

正式产品名称为 WorldLoom，产品介绍、设计与用户界面使用该名称。新 MCP 工具采用 `worldloom_` 前缀。公开代码、构建包及持久格式的名称迁移分别列出目标名称、兼容映射、消费入口和数据影响，按对应接口版本实施并验收。现有技术标识的解析与迁移由工程兼容契约维护。落点见[13](13-mcp-and-external-agent.md)、[18](18-reference-implementation-roadmap.md)和[兼容说明](../COMPATIBILITY.md)。

### DS3-DEC-18 · 持续演化可以改变法则和模型

持续演化可以提出内容、法则、模型、绑定及语义配置的变化，由作者按类别配置自动采用或人工确认。系统执行所需开发、构建、测试、注册、预览、兼容与迁移，在当前授权和基线上采用。世界保留源与目标版本、进行中工作处置及实际结果，保存恢复继续其已采用语义。落点见[08](08-narrative-llm-system.md)、[12](12-mod-plugin-world-package.md)、[21](21-time-causality-model.md)和[32](32-world-runtime-persistence-contract.md)。

### DS3-DEC-19 · 世界独立与显式连接

各世界分别维护其定义、状态、过程和历史，由作者为指定实例及分支配置连接和跨世界作用范围。两端分别确认授权、作用方向、概念及时间映射、身份与义务、采用和恢复条件。共享服务、应用或模型时继续保留各世界语境，跨世界操作关联共同身份与两端实际回执。落点见[14](14-server-and-network.md)、[20](20-world-meta-model.md)和[21](21-time-causality-model.md)。

### DS3-DEC-20 · 查询触发按作者配置并沿用变化采用政策

作者配置哪些查询可以触发推进、细化或补全，声明其主体、范围、预算和等待条件，所产生变化继续执行对应采用政策。查询可收紧为读取已采用边界，固定历史查询保留原语境。请求、计算、候选、采用及实际回答边界分别交付，失联或取消等待后通过原操作核对结果。落点见[23](23-materialization-consistency-model.md)、[13](13-mcp-and-external-agent.md)和[32](32-world-runtime-persistence-contract.md)。

### DS3-DEC-21 · 作者配置目标驱动的参与方式

作者按演化目标配置观察评估、提出候选或自动执行及其切换条件，声明作用范围、允许操作、保留项、预算和完成判据。执行沿用世界法则及变化采用政策，任务关联原始意图、计划、实际产物、世界结果和评价。角色目标及服务调度按各自职责处理。落点见[08](08-narrative-llm-system.md#7-持续演化目标与执行方式)、[11](11-command-and-creator-system.md)和[22](22-epistemic-knowledge-model.md)。

### DS3-DEC-22 · 目标与评价标准按政策演化

模型可以提出演化目标及评价标准的调整，由作者分别配置自动采用或人工确认。采用依据当前有效政策、真实授权及实际差异，新版本生效后核对进行中计划。各次评价绑定目标与标准版本，原目标的历史结果和未完成项保留原语境。落点见[08](08-narrative-llm-system.md#8-目标与评价标准的演化)、[11](11-command-and-creator-system.md#4-完成判据与评价)和[32](32-world-runtime-persistence-contract.md)。

### DS3-DEC-23 · 应用升级处置由作者按接入契约配置

世界升级涉及应用语义不相容时，作者按应用或能力配置阻止升级、同步迁移、暂缓接入或隔离使用。处置遵循应用接入契约，采用前核对需求、实际提供能力、映射及共同条件，分别保存世界、应用和绑定的真实结果。隔离使用关联明确的历史边界或独立实例及分支。落点见[14](14-server-and-network.md#7-世界升级与应用兼容处置)、[27](27-world-composition-and-conformance.md#4-使用方的能力需求)和[32](32-world-runtime-persistence-contract.md)。

### DS3-DEC-24 · 采用政策自身按政策演化

模型和 Agent 可以提出采用政策调整，作者为政策变更配置自动采用或人工确认。采用根据实际差异，使用决定前有效的政策和真实授权。复合变化在声明的共同边界完成源政策检查，新政策生效后的后续操作再使用新配置。待办候选及已记录审核按其实际范围和有效条件重新判断。落点见[08](08-narrative-llm-system.md#22-采用政策自身的演化)、[13](13-mcp-and-external-agent.md)和[32](32-world-runtime-persistence-contract.md)。

### DS3-DEC-25 · 政策继承、覆盖与组合由作者声明

世界级、地区级、类别及其他作用域政策按作者显式配置解析继承、覆盖与组合，未声明的冲突返回待处理。解析列出实际类别、范围、版本、来源、有效约束、预算及审核要求，正式采用核对当时有效配置和真实授权。审核绑定已审阅内容、范围及条件，决定变更与实际采用保留可核对顺序。落点见[08](08-narrative-llm-system.md#21-政策匹配继承与组合)、[16](16-observability-benchmark-security.md)和[政策验证场景](30-contrasting-world-specifications.md#12-采用政策与审核决定场景)。

### DS3-DEC-26 · 有权作者显式确认首项政策初始化

已运行世界从未初始化政策变更类别时，模型或 Agent 可以准备首项政策候选，由具有政策管理权限的作者显式确认。初始化核对实际配置历史、确切内容、预期初始化状态及当前管理和采用授权，在共同边界保存首项政策、初始化状态与结果。后续政策修改按已生效政策处理，既有配置的删除、停用或冲突保留其初始化历史。落点见[08](08-narrative-llm-system.md#23-首项政策变更规则的初始化)、[13](13-mcp-and-external-agent.md)和[32](32-world-runtime-persistence-contract.md)。

### DS3-DEC-27 · 分支目标政策由作者配置创建方式

作者配置运行或推演分支的创建政策，明确继承来源历史边界或采用指定定义及政策，核对当前服务授权与必要迁移。分支固定真实来源，世界过程、模型状态、平台任务、审核及执行资格分别接续，成果采用检查完整语义候选和目标当前条件。落点见[21](21-time-causality-model.md#8-分支创建政策与执行语境)、[13](13-mcp-and-external-agent.md)和[分支场景](30-contrasting-world-specifications.md#13-分支创建与成果采用场景)。

### DS3-DEC-28 · 支持外部系统双向接入并独立授权实际操作

WorldLoom 通过作者明确配置的连接及用途接入外部数据，并向外部系统发起实际操作。世界许可、外部访问执行授权及真实结果分别核对，输入保存来源、映射和时间，执行保存稳定业务身份及实际回执。世界采用、分支恢复和外部修正各自保留阶段及来源，按对端能力组织重试、核对及补偿。落点见[26](26-protocol-normative-specification.md#4-外部系统连接)、[13](13-mcp-and-external-agent.md)和[外部场景](30-contrasting-world-specifications.md#14-外部系统双向接入场景)。

### DS3-DEC-29 · 多来源控制及交接由作者配置

作者为角色或其他可控主体配置独占、协作、优先及可扩展方式，明确来源、范围、组合、冲突和交接。控制绑定关联实际身份、政策及有效修订，交接处理排队意图、进行中行动、模型任务和反馈，控制、观察、创作及外部执行各自核对其授权。世界行动引起控制关系变化时，通过已采用映射及服务授权建立有效绑定。落点见[22](22-epistemic-knowledge-model.md#7-多来源控制与交接)、[13](13-mcp-and-external-agent.md)和[控制场景](30-contrasting-world-specifications.md#15-多来源控制与交接场景)。

### DS3-DEC-30 · 订阅按用途声明事件及状态交付

作者按用途配置完整事件、最新状态或二者，分别声明交付及恢复要求。订阅保存确切应用、实例及分支、视图与流版本、初始及续接边界和各类消费进度。重连按当前授权和实际覆盖处理，完整事件补取、状态基线重建及播放恢复分别交付。落点见[14](14-server-and-network.md#8-订阅交付与消费进度)、[29](29-presentation-interaction-and-immersion.md#7-持久消费与播放恢复)和[交付场景](30-contrasting-world-specifications.md#18-订阅交付与消费恢复场景)。

### DS3-DEC-31 · 平台数据按作者政策保留及处置

作者为平台保存的数据配置保留、归档、摘要和实际删除方式，先处理依赖，明确查询、恢复及历史能力的变化。计划核对当前政策、真实授权、活动引用及受控副本，分别确认归档验证、索引切换、在线清理、备份等实际阶段，保存实际可用范围和历史语境。落点见[32](32-world-runtime-persistence-contract.md#数据保留归档与删除)、[16](16-observability-benchmark-security.md#6-记录保存与运行度量)和[数据场景](30-contrasting-world-specifications.md#19-数据保留归档与删除场景)。

### DS3-DEC-32 · 模型按作者声明范围持续学习与自适应

模型可以在世界运行中持续学习或自适应，由作者声明允许变化的状态、数据及范围。范围内更新按已采用运行契约执行，超出范围的变化沿相应模型变更政策采用。学习状态具有自己的修订、来源和生效边界，保存、分支、模型替换及数据处置关联其实际依赖和执行资格。落点见[07](07-driver-algorithm-framework.md#9-运行中的学习与自适应)、[32](32-world-runtime-persistence-contract.md)和[学习场景](30-contrasting-world-specifications.md#20-运行学习与自适应场景)。

### DS3-DEC-33 · 历史补全后果由作者按类别配置

运行中补全此前未确定的过去时，作者按类别配置补充说明、影响当前及未来、发起历史重算及可扩展方式，核对已确定历史、规则和实际外部效果。内容保留发生或适用时间、来源及实际采用边界，完整影响计划衔接候选、预览、审核、当前变化和对应历史采用，查询按所选记录边界解释。落点见[21](21-time-causality-model.md#10-历史内容的时间与来源)、[23](23-materialization-consistency-model.md#10-组合查询与分页读取)和[历史场景](30-contrasting-world-specifications.md#22-历史设定补全与重算场景)。

### DS3-DEC-34 · 共同接口按版本收敛并分别绑定运行配置

共同服务契约 v1 固定引用、模式、规范化及内容身份、首批工具参数、授权判定、操作转换、采用与保存事实和错误恢复，交付对应 JSON Schema。世界语义及执行、存储和服务能力配置分别引用确切版本。原生 SCALAR、RELATIONS、WLC1、WLJ1 和 WAL1 按其实际适配范围检查，时间区间同时标明用途和端点。此项为依据现有原则确定的技术约定，落点见[17](17-reference-api-and-schema.md#共同服务契约-v1-与配置身份)与[共同接口场景](30-contrasting-world-specifications.md#26-共同接口与授权适配场景)。
