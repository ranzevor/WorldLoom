# 17. 概念映射与共同接口契约

| 世界概念 | 开发接口 |
|---|---|
| 通用定义、模式、语义配置与注册 | [共同定义契约](20-world-meta-model.md#7-可扩展定义的共同契约)及[能力声明](07-driver-algorithm-framework.md#21-能力声明与模式) |
| 世界包、草稿、预览、发布与安装 | [世界包开发接口](../api/world-packages.md) |
| MCP 创作、模型开发、生成任务与世界参与 | [MCP 工具契约](13-mcp-and-external-agent.md)及[MCP 工程规约](../../engineering_specs/07_layer_x_external_lld/07_MCP_EXTERNAL_AGENT_BRIDGE_LLD.md) |
| 模型能力、结果类别、协作与版本 | [模型契约](07-driver-algorithm-framework.md) |
| 能力需求、语义兼容与检查报告 | [兼容判定契约](27-world-composition-and-conformance.md#4-使用方的能力需求)及[MCP 检查工具](13-mcp-and-external-agent.md#3-工具目录与语义) |
| 世界升级与应用接入处置 | [升级处置契约](14-server-and-network.md#7-世界升级与应用兼容处置) |
| 创作意图、跨步骤任务与完成判据 | [意图及任务契约](11-command-and-creator-system.md)及[MCP 任务工具](13-mcp-and-external-agent.md#3-工具目录与语义) |
| 演化目标、执行方式与评价标准 | [持续演化目标契约](08-narrative-llm-system.md#7-持续演化目标与执行方式) |
| 模型组合、耦合求值与相容替代 | [组合及联合求解契约](07-driver-algorithm-framework.md#5-模型组合与依赖) |
| 实际来源、结果解释、对照与异常恢复 | [诊断契约](16-observability-benchmark-security.md)及[工程诊断接口](../api/observability.md) |
| 自动采用、人工确认及内容、法则与模型演化 | [变化采用契约](08-narrative-llm-system.md) |
| 实例运行、应用绑定与世界连接 | [服务契约](14-server-and-network.md)及[MCP 工具目录](13-mcp-and-external-agent.md#3-工具目录与语义) |
| 查询执行、推进与补全触发 | [查询执行契约](23-materialization-consistency-model.md#9-查询执行与变化触发) |
| 多人及 Agent 草稿协作 | [作者协作契约](12-mod-plugin-world-package.md#8-多人及-agent-协作创作) |
| 观察来源、知识状态与表现反馈 | [观察与表现开发接口](../api/observations.md) |
| 持久身份、发行地址与分支 | [身份开发接口](../api/identity.md) |
| 分支创建、过程接续与成果采用 | [分支契约](21-time-causality-model.md#8-分支创建政策与执行语境)及[MCP 工具](13-mcp-and-external-agent.md#3-工具目录与语义) |
| 外部数据及实际操作 | [外部接入契约](26-protocol-normative-specification.md#4-外部系统连接)及[MCP 工具](13-mcp-and-external-agent.md#3-工具目录与语义) |
| 检查点、日志、迁移与恢复 | [持久化接口](../api/persistence.md) |
| 接口与格式迁移 | [兼容说明](../COMPATIBILITY.md) |

运行时调用见[运行时接口](../api/runtime.md)，完整定义运行见[原生会话接口](../api/definition-runtime.md)，类型和错误码见[开发参考](../api/reference.md)。

规范值、完整定义目录和字段类模式的原生接口见[定义内容与不可变目录](../api/definitions.md)。

## 第一批工程接口的复用与调整

以下列出现有工程位置与相应设计增量。共同服务字段、模式和操作转换由本文的[共同服务契约 v1](#共同服务契约-v1-与配置身份)固定，原生接口通过具名适配映射其已支持范围。

| 能力 | 当前复用入口 | 第一批设计增量 |
|---|---|---|
| 草稿与依赖 | 世界包草稿、锁定和来源解释接口 | 保存模式与语义配置引用，锁定完整定义及模型依赖 |
| 定义内容 | 世界包内容编码及加载接口 | 按模式持有完整内容，关联规范化身份与现有格式校验信息 |
| 模型目录 | `WorldModelContract`、`WorldModelRegistry`、`WorldModelLease` | 增加可扩展能力声明、模式引用及确切制品身份，提供语义配置适配 |
| 类编译与注册 | 自然语言候选类编译器、类版本注册表 | 完整父类与 Trait 约束、拥有型定义、确切依赖及内容一致性检查 |
| 预览与实例创建 | 拥有型预览会话、通用包运行时工厂 | 依据锁定定义和能力绑定构造候选，完整成功后交付 |
| 世界采用 | 世界运行时及模型采用接口 | 注册、发布和实例采用分别关联结果，保留基线与实际采用回执 |

当前源码入口包括[模型目录](../../src/package/include/worldloom/package/world_model_registry.hpp)、[拥有型预览会话](../../src/package/include/worldloom/package/world_package_preview_session.hpp)、[通用包运行时](../../src/package/include/worldloom/package/world_package_general_runtime.hpp)、[候选类编译器](../../src/narrative/include/worldloom/narrative/natural_language_compiler.hpp)和[类版本注册表](../../src/kernel/include/worldloom/kernel/class_revision.hpp)。

原生代码通过适配复用已支持的运行语义，新增公共命名、版本及旧数据处理按[实施计划](18-reference-implementation-roadmap.md)与[兼容契约](../COMPATIBILITY.md)落实。

## 第一批逻辑接口与采用条件

定义、模式、模型及能力引用携带稳定标识、确切版本和内容标识。操作上下文包含授权主体、项目或世界范围、预期修订、业务键及对应预算。模式决定内容结构，输入及结果由声明的模式校验。

| 逻辑操作 | 输入 | 结果与采用条件 |
|---|---|---|
| 发现能力 | 授权范围、目录修订、所需定义或任务模式 | 返回有界目录、模式、确切实现及缺项，调用方保存本次选择的目录语境 |
| 编译定义 | 模式、语义配置、候选内容、确切依赖、草稿及目录基线 | 返回拥有型候选、规范化内容、标识和诊断，失败保留旧候选与草稿 |
| 注册定义 | 完整编译候选、预期目录修订和业务键 | 服务重新核对内容、依赖及身份，原子发布或复用已有定义，返回定义引用与目录结果 |
| 读取定义 | 确切定义引用及授权范围 | 返回完整内容、锁定依赖、模式和必要来源，拥有型结果或租约覆盖实际读取寿命 |
| 检查世界组合 | 草稿、语义配置、模型能力及定义锁定集 | 返回组合结果、缺项、冲突与可预览绑定，基线变化后重新检查受影响条件 |
| 恢复定义依赖 | 保存的引用、格式版本、来源与恢复语境 | 返回可用的完整依赖及原语义绑定，缺项和迁移条件分别交付 |

编译、注册和实例采用各自返回操作身份、阶段、产物及持久化状态。相同业务键与相同输入复用原结果，输入不一致返回冲突。并发注册在发布边界重新核对目录及内容，已有相同定义可复用，新依赖或草稿变化形成明确的后续操作。

MCP 的 `worldloom_compile_definition`、`worldloom_register_definition` 和 `worldloom_get_definition` 映射到上述共同服务。`worldloom_create_class_revision` 选择类与 Trait 模式并组合编译及注册步骤，保持其草稿及世界采用结果可分别查询。工具输入输出由[MCP 主契约](13-mcp-and-external-agent.md)的上下文、权限与恢复规则约束。

## 共同服务契约 v1 与配置身份

**DS3-API-01 · 公共字段由版本化模式固定。** 本节及[共同模式](../../engineering_specs/02_architecture_and_icd/schemas/worldloom-common-v1.schema.json)定义共同服务契约 v1，模式身份为 urn:worldloom:common:1，采用 JSON Schema 2020-12。MCP 的 arguments 按对应 Request 定义校验，structuredContent 按对应 Result 定义校验，共同结果满足 ToolResult，产生业务操作的结果同时满足 MutationResult。进程内接口映射同一字段与语义，拥有型结果或租约覆盖使用寿命。

| 版本维度 | 引用与责任 |
|---|---|
| 公共服务契约 | contract_version 固定为字符串 1，管理本节字段、错误和状态转换 |
| 世界语义配置 | semantics 及确切能力锁定集负责概念、状态、操作、查询、时间与历史解释 |
| 执行及保存配置 | execution_profile、storage_profile 和授权绑定声明运行器、隔离、格式及确认条件 |
| 服务能力配置 | ServiceProfile 锁定实际工具、输入输出模式、所需检查、完成范围和保存级别 |

服务发现交付确切 ServiceProfile，后续请求在 context.service_profile 引用它。配置只列明实际支持的能力及运行范围，声明第一批完整作者流程的配置交付本节全部工具。阶段一的定义与能力配置按其实际工具范围验收，阶段二继续交付完整创作、实例查询、保存及恢复链路。

原生适配分别登记下列已有配置及证据。

| 原生配置 | 已有格式及含义 | 对应适配检查 |
|---|---|---|
| SCALAR | WLC1 schema 2，WLJ1 日志，单进程、单分支、单时间域 | 作者、预览和实例构建逐项核对确切发布及内容 |
| RELATIONS | WLC1 schema 3，WLJ1 日志，完整关系事实、来源和祖先链 | 模型注册及生命周期核对关系配置，作者、预览和 WAE1 的现有入口返回其实际不支持范围 |
| WAL1 参考存储 | 原生增量日志及对应重放入口 | 日志载荷、顺序、恢复和同步按[WAL 规格](../../engineering_specs/03_layer_k_kernel_lld/08_WAL_PERSISTENCE_REPLAY_ENGINE_LLD.md)检查 |

SCALAR 和 RELATIONS 的确切定义、时间域及安装版本由实例绑定。原生参考定义版本 2 的时间推进覆盖 (来源时刻, 目标时刻]，期限和评价窗口另按所选规则声明。数据格式、世界语义和共同服务版本各自检查兼容，映射依据见[运行](../api/runtime.md)及[保存接口](../api/persistence.md)。

## 公共类型与引用

**DS3-API-02 · 引用固定拥有者、对象和版本。** 公共 JSON 对象按模式列明字段，扩展数据放入具名 TypedValue。可选字段以缺席表示，空集合表达已知的空结果；null 仅在领域模式允许的位置使用。字符串按 Unicode 标量序列编码为 UTF-8，标识和内容逐字比较。

| 类型 | 固定字段及含义 |
|---|---|
| ResourceRef | authority、kind、id，由实际管理服务解析对象身份 |
| VersionRef | resource、version、content_id，引用不可变模式、定义、制品、政策、配置或报告 |
| SnapshotRef | resource、revision，引用可变目录、草稿、操作或世界边界的一项确切修订 |
| TypedValue | schema 为确切 VersionRef，value 按该模式校验并完整持有 |
| Dependency | role、reference，按声明顺序保存有语义的确切依赖 |
| Scope | project 必需，world、instance、branch 和 application_binding 按目标提供，绑定逐项核对归属 |
| Revision | 规范十进制字符串，范围为 0 至 18446744073709551615，非零起始要求由对象类型规定 |
| ContentId | sha256: 加 64 个小写十六进制字符 |
| Limits | 请求、结果、嵌套、集合、字符串、定义及待办操作额度，全部为正的 Revision 数值 |

VersionRef.version 是所属资源版本契约中的确切字符串。版本范围在依赖解析阶段处理，锁定及读取使用确切引用。目录为共同模式的每个 $defs 入口提供确切模式引用，引用的制品包含解析本地 $ref 所需的完整模式文档，资源身份同时绑定入口片段。修订解析先核对无符号 64 位范围，溢出返回模式错误。标识最长 256 个 Unicode 标量；用途说明最长 1024 个，原因说明最长 4096 个；服务配置进一步核对 UTF-8 字节及集合预算。目录分页 limit 的公共范围为 1 至 1000，实际配置的额度同时适用。

DefinitionBody 固定 content、semantics、dependencies。CompiledDefinition 保存候选 SnapshotRef、完整 body、规范化版本、content_id 和检查证据。DefinitionRecord 保存不可变 reference、完整 body、规范化版本和 source_operation。候选存储拥有完整输入，注册服务重新核对候选内容、模式、语义和全部依赖。

CapabilityDescriptor 固定输入、输出、错误及可选持久状态模式，锁定依赖、执行、组合、保存和检查契约，并交付实际可用阶段和相容配置。availability 的 declared、built、tested、registered 表达工程阶段，世界采用通过对应实例绑定与回执查询。TypedValue.schema 必须可解析，服务在结构检查后按实际模式验证 value，再执行相应语义及组合检查。

## 规范化、内容身份与业务输入身份

**DS3-API-03 · v1 编码保留完整有效内容。** worldloom.value/1 将经过模式规范化的 JSON 值编码为以下字节序列。长度与数量使用无符号 64 位小端整数，预算和溢出在分配前核对。

| JSON 值 | 标签及后续内容 |
|---|---|
| null | 单字节 0x00 |
| false / true | 单字节 0x01 / 0x02 |
| 数字 | 0x03、ASCII 规范数字的字节长度、对应 ASCII 字节 |
| 字符串 | 0x04、UTF-8 字节长度、原始 UTF-8 字节 |
| 数组 | 0x05、元素数量、按原顺序编码的每个元素 |
| 对象 | 0x06、成员数量，按键的 UTF-8 无符号字节序排列后依次编码键字符串和值 |

规范数字按 JSON 十进制原值精确解析，表示为带可选负号的整数系数加 e 和十进制指数。非零系数去掉前导及末尾零，指数按移位调整，指数形式为 0 或 -?[1-9][0-9]*。零统一为 0e0。1、1.0、10e-1、1e-0 和 1e+000 均编码为 1e0，1.20 编码为 12e-1。编码器保留超出二进制浮点精确范围的十进制整数；需要区分整数种类、浮点位模式或其他数值语义的模式以显式标签及字符串或字节载荷表达。对象重名键、非法 Unicode、非有限 JSON 数字及预算超限在编码前拒绝。字符串保留其原始标量序列。

定义内容身份计算 SHA-256(UTF-8("WorldLoomDefinition/1")、0x00、worldloom.value/1(DefinitionBody))。模式的规范化能力固定默认值展开、集合排序及等价规则，返回经过检查的规范化内容；输入字段顺序和 JSON 数字写法按上述规则处理，数组顺序、模式引用、语义配置及全部确切依赖进入内容身份。

业务输入身份计算 SHA-256(UTF-8("WorldLoomOperation/1")、0x00、worldloom.value/1 的对象)。该对象固定 tool、contract_version、服务端建立的 principal、完整 context 和 input，其中 context 仅省略 business_key。JSON-RPC 请求标识、连接、进度通知、检查时刻和授权判定回执保存在各自记录。相同主体、作用域、工具与业务键先定位原操作，再比较完整规范化输入；输入相同读取原结果，输入不同返回业务键冲突。读取原结果重新核对当前交付权限。修改输入后使用新业务键，并通过 parent_operation 关联原任务。

注册服务重新计算内容身份，命中后比较完整规范化字节，冲突保留原目录和输出。旧格式指纹及校验继续关联其原始格式与载荷，适配记录另存共同内容身份及映射。

## 第一批工具的固定模式

**DS3-API-04 · 工具输入与完成范围共同声明。** 以下模式均位于共同模式的 $defs，名字与字段具有确定对应。每项 arguments 固定 contract_version、context、input。context 包含 Scope、service_profile、expected、purpose、budget_refs，业务操作另有 business_key，可选 parent_operation 和 extensions。expected 中每个目标至多出现一次，输入内确切来源与相同目标的 expected 一致。

| 工具 | Request 模式及 input 字段 | Result 模式与必要 data.value |
|---|---|---|
| worldloom_list_capabilities | ListCapabilitiesRequest，categories、limit、可选 cursor | ListCapabilitiesResult，CapabilityPage |
| worldloom_compile_definition | CompileDefinitionRequest，draft、catalog、body | CompileDefinitionResult，CompiledDefinition |
| worldloom_register_definition | RegisterDefinitionRequest，candidate、catalog | RegisterDefinitionResult，DefinitionRecord |
| worldloom_get_definition | GetDefinitionRequest，definition | GetDefinitionResult，DefinitionRecord |
| worldloom_create_world_draft | CreateWorldDraftRequest，template 或 schema 与 semantics | CreateWorldDraftResult，DraftRecord |
| worldloom_get_world_draft | GetWorldDraftRequest，draft、可选 revision | GetWorldDraftResult，DraftRecord |
| worldloom_edit_world_draft | EditWorldDraftRequest，draft、edits | EditWorldDraftResult，DraftEditResult |
| worldloom_validate_world_draft | ValidateWorldDraftRequest，draft、catalog、semantics、execution_profile | ValidateWorldDraftResult，ValidationReport |
| worldloom_preview_world | PreviewWorldRequest，draft、validation、recipe、inputs、queries、execution_profile | PreviewWorldResult，PreviewResult |
| worldloom_publish_world | PublishWorldRequest，draft、validation、preview、dependencies | PublishWorldResult，WorldReleaseRecord |
| worldloom_create_world | CreateWorldRequest，release、initial、execution_profile | CreateWorldResult，InstanceResult |
| worldloom_query_world | QueryWorldRequest，world、query、mode、view、可选 cursor | QueryWorldResult，WorldQueryResult |
| worldloom_create_checkpoint | CreateCheckpointRequest，world、destination、storage_profile | CreateCheckpointResult，CheckpointResult |
| worldloom_restore_checkpoint | RestoreCheckpointRequest，checkpoint、target、execution_profile、storage_profile | RestoreCheckpointResult，RestoreResult |
| worldloom_get_operation | GetOperationRequest，lookup | GetOperationResult，operation 为原操作快照 |

编译、注册、创建、编辑、检查、预览、发布和恢复按 MutationContext 保留操作身份及结果。纯读取按 RequestContext 核对当前权限。所有结果携带 contract_version，数据按 TypedValue 交付，已接纳的业务操作或后台工作同时交付 OperationSnapshot。接纳前的工具错误返回 error，结果可读取实际已建立的操作时同时交付其引用和阶段。ServiceProfile.tools 的 input_schema 指向完整 arguments，output_schema 指向完整 structuredContent，分别满足本表对应模式；data.schema 另固定本工具业务数据的确切模式。缺少可解析模式和必需输出的工具按实际声明或构建阶段交付。

成功读取和正常 completed 结果包含本表必要产物。交付失败时通过 error 保存本次真实失败，已确认的 OperationSnapshot 继续保留原阶段，产物按当前读取资格交付。DraftRecord 固定草稿修订、完整 TypedValue 内容、语义、目录和依赖；DraftEditResult 另有差异与诊断。ValidationReport 固定全部来源、运行配置、检查、绑定、诊断及实际结论；PreviewResult 另保留场景、输入、查询、结果与独立边界。WorldReleaseRecord 锁定定义、依赖、语义、政策及检查和预览依据；InstanceResult 固定世界、实例、分支、发布及边界。WorldQueryResult 保留实际边界、语义、时间、视图、回答及覆盖。CheckpointResult 和 RestoreResult 固定源检查点、实际边界、配置及各自保存回执。

从空草稿创建时明确提供 schema 与 semantics，从模板创建时使用 template 锁定的模式与语义。编辑时的 input.draft 和覆盖恢复时的 input.target 构成严格写入基线，完整采用前重新核对；其余来源快照及 context.expected 按各自用途检查。

PreviewResult 的 results 与 queries 数量相等并按索引逐项对应。每项按对应查询能力的输出或错误模式交付，未能回答的查询仍保留结果位置、实际状态及覆盖或错误。语义检查核对数量、对应查询及各项模式，防止遗漏或错配。

编译产物、检查报告和预览均关联确切草稿、目录、定义、语义及运行配置。发布核对这些产物覆盖实际发布内容，输入变化时重新检查受影响条件。create_world 核对目标创建权限和初始内容，完整成功后交付实例。catalog 引用固定实际计算来源，context.expected 中列出的修订另外构成严格前置条件。目录有并发变化时，服务重新检查实际依赖及组合条件，允许的既有定义复用保留真实来源；显式前置条件失效则返回修订冲突，重新读取或重新检查形成具名后续操作。

QueryWorldRequest 固定首批只读查询的参数形态。推进、补全、分页变化流、扩展开发及其他工具在对应能力配置中交付各自的确切输入输出模式，复用同一引用、授权、结果及恢复字段。服务工具列表交付其当前配置的实际支持范围。

## 授权适配与采用顺序

**DS3-API-05 · 授权判定具备固定输入、结果和边界。** 身份适配器从实际接入材料建立 PrincipalRef，并保存核验依据。ResolvePrincipal、EvaluateAuthorization、ValidateAuthorizationBoundary 是宿主适配操作，分别交付主体依据、判定和对应阶段的边界核验。

| 结构 | 必需内容 |
|---|---|
| PrincipalRef | authority、subject，分别表示可信来源和该来源内主体 |
| AuthorizationRequest | operation、principal、action、targets、scope、purpose、input_identity、phase |
| AuthorizationDecision | decision、principal、request_identity、outcome、scope、clock、checked_at、evidence |
| 条件字段 | allowed 或 denied 提供实际 authority_revision；unavailable 可提供明确标为最后已知状态的 last_known_authority_revision；expires_at、delegation、boundary_guard 按实际绑定及所需保证提供 |

phase 固定为 accept、execute、decide、deliver、recover。outcome 固定为 allowed、denied、unavailable，后两种结果携带具体错误及恢复动作。clock 引用本次核验实际使用的已绑定时钟，解释 checked_at 及同一时钟下的 expires_at；来源失联时记录实际本地检查时刻与失败依据。授权修订按来源契约解析。访问密钥和真实身份材料由身份适配器管理，业务操作保留引用及获准核验依据。

request_identity 计算 SHA-256(UTF-8("WorldLoomAuthorization/1")、0x00、worldloom.value/1(AuthorizationRequest))，判定绑定完整请求、实际覆盖和对应检查阶段。evidence 为核验依据的确切 SnapshotRef，接入身份来源与作出权限判定的服务分别通过各自引用解析。

服务根据工具及实际变化生成权限请求，核对目标、用途和范围。授权适配声明修订可见性、撤销生效及其与采用决定的顺序，正式采用将相应边界核验作为前置依赖。具名修订守卫或持久授权承诺的引用进入采用记录，所选配置核对它们提供的实际保证。来源失联返回 unavailable，范围或资格已失效返回 denied；缺少所需顺序保证返回能力缺项。

撤销在授权边界前生效时，尚未决定的采用重新核对资格。持久采用决定已成立时，恢复沿[既有决定顺序](08-narrative-llm-system.md#10-审核决定与采用边界)核对原决定及实际结果，执行者另核当前恢复权限。审核者资格变化继续由有效政策解释，新增外部执行或补偿核对当前外部授权。

## 操作状态、采用与保存

**DS3-API-06 · 执行状态与已发生事实分别保存。** OperationSnapshot 固定操作身份及修订、实际主体、工具、input_identity、status、取消请求及其操作引用、产物、采用阶段、保存回执、子操作和具体错误。每次状态转换形成新操作修订，并和对应副作用保持可恢复关联。

| 当前 status | 允许的后续状态 | 成立条件 |
|---|---|---|
| queued | running、waiting、cancelled、rejected、failed | 完成领取或真实接纳检查，取消完成后才进入 cancelled |
| running | waiting、candidate_ready、completed、rejected、failed、cancelled、result_unknown | 分别保存实际执行、候选、已发生效果及失败范围 |
| waiting | running、rejected、failed、cancelled、result_unknown | 保存等待原因及继续入口，条件具备后核对当前资格 |
| candidate_ready | running、waiting、completed、rejected、failed、cancelled、result_unknown | 按本操作的后续检查及采用职责继续 |
| result_unknown | 经原操作核对后的真实状态 | 先核对执行者、原决定和已有结果，保留未知阶段及核验依据 |
| completed、rejected、failed、cancelled | 同一终态的结果读取，或关联独立恢复操作 | 终态结果及来源保存，新执行与补偿有各自身份 |

cancel_requested 表示取消请求已记录，cancel_operation 引用其真实请求及处理。决定前停止须确认活动工作和副作用范围；持久采用决定后核对实际阶段并按原决定恢复，效果修正通过关联新操作表达。计算失败后的再次执行由独立恢复操作关联原操作及原业务键，原终态保持可查询。

恢复操作通过对应工具或已有恢复入口提交，使用自己的业务键，并以 parent_operation 关联原操作。恢复输入固定原决定、已有结果及待完成范围，当前执行资格和实际依赖按对应阶段核对。

rejected 和 cancelled 限于本操作尚未形成持久采用决定的阶段，adoption 为 not_applicable 或 not_decided。父任务停止剩余工作时，已采用子操作保留各自实际结果。已经决定或采用的本操作通过 running、waiting、failed、result_unknown 或达到完成条件后的 completed 表达实际阶段。

adoption.stage 固定为 not_applicable、not_decided、decided、applied、result_unknown。decided 保存持久决定引用及所需条件，applied 保存实际边界和采用回执。执行状态 result_unknown 与已确认的决定或产物同时保留。编译或注册完成按各自承诺产物判断，父任务完成继续按实际创作目标评价。

每项 PersistenceReceipt 固定 subject、profile、level、status 和 receipt。subject 引用确切对象修订；level 为 memory、recoverable、durable，分别对应本进程可用、按所选恢复契约可重建、达到所选配置声明的持久同步边界。status 为 confirmed、unconfirmed、failed，报告实际保存结果。采用决定、目录或草稿、世界结果分别有自己的回执。ServiceProfile.tools 为每个操作固定完成范围、必需检查及 recoverable 或 durable 级别，达到相应产物和保存条件后交付 completed。

采用已经发生而后续保存或结果交付失败时，保留实际采用与已有回执，操作报告具体失败或待核对阶段并建立恢复入口。持久决定、完整采用和最终保存的协调按实际存储配置执行，恢复先取得原决定和已发生结果。

## 错误、恢复与符合性

**DS3-API-07 · 错误保留类别、对象、阶段和动作。** ServiceError 固定 category、code、phase、targets、reason、可选 details 和 recovery。reason 及获准详情按接收者的用途和读取范围生成，技术引用通过对应技术渠道解释。协议错误由 MCP 适配器映射，已形成业务裁定的拒绝同时保留原操作。

| 公共 code | category | 处理 |
|---|---|---|
| WL_PROTOCOL_UNSUPPORTED | protocol | 返回共同支持版本及对应适配入口 |
| WL_SCHEMA_INVALID | schema | 修正具体字段、类型或容量，新业务输入使用新键 |
| WL_AUTH_DENIED / WL_AUTH_UNAVAILABLE | authorization | 核对当前权限或恢复授权来源，读取原操作及真实阶段 |
| WL_REVISION_CONFLICT / WL_IDEMPOTENCY_CONFLICT | conflict | 读取当前基线或原操作，输入变化建立关联新操作 |
| WL_CONTENT_CONFLICT | conflict | 核对内容身份及完整规范化字节，保留既有目录 |
| WL_CAPABILITY_MISSING | missing_capability | 定位所需能力、配置及扩展入口 |
| WL_RULE_REJECTED | business_rejection | 读取实际裁定及允许的后续行动 |
| WL_BUDGET_EXHAUSTED | budget | 核对真实额度、已耗用及继续条件 |
| WL_EXECUTION_FAILED | execution | 查询已完成阶段和副作用，按原任务准备恢复 |
| WL_PERSISTENCE_FAILED | persistence | 核对各目标的真实保存回执，继续对应恢复 |
| WL_RESULT_UNKNOWN | result_unknown | 查询原操作及实际执行结果，核对后恢复 |

本节公共 code 映射到现有原生错误时，同时保留原生错误的适用配置与获准技术细节。新类别、状态转换及字段含义通过新共同契约版本发布，领域模式及可选能力按其独立版本和兼容范围演进。第一批配置的具体符合性输入与预期见[共同接口场景](30-contrasting-world-specifications.md#26-共同接口与授权适配场景)。
