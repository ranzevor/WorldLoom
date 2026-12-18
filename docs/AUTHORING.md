# 在 WorldLoom 创作

启动 `worldloom_host`，使用作者身份登录[本机工作台](http://127.0.0.1:18090/)。填写标题，选择「创建空白作品」或打开已有作品。要用本地世界包，先在[宿主配置](BUILD.md#构建工作台和独立游戏)中指定包目录。

## 定义与修订

在创作面板设置对象、属性、关系、计算、时间、行动与视图。作品定义指定每个视图可以读取的输入和可执行的交互。修改定义会产生新修订，已经运行的实例沿用自己的开局、依赖和进度。

### 工作台和外部 Agent 的共同接口

工作台的 MCP 服务选择器显示各角色的入口与工具。一般操作通过 `/mcp` 访问。创作角色使用 `/mcp/creation/<角色标识>`，由成员管理分配身份。创作统筹使用 `/mcp/creation/director`。同一角色也可用 `--stdio-mcp --creation-role <角色标识>` 连接。

| 角色标识 | 创作职责 |
|---|---|
| `director` | 分配需求、组合角色提交、管理草稿和发行准备 |
| `space`、`data` | 空间度量、连续场、邻域与分页资源 |
| `systems`、`population` | 演化、时间、对象、关系与群体 |
| `play`、`visual`、`interaction` | 玩法、角色、视图、数据通道与输入 |
| `modeling`、`extension`、`build` | 数学模型、扩展实现与独立构建 |
| `release` | 整理依赖并按授权交付 |

Streamable HTTP 客户端使用获授权角色的 Bearer 凭证初始化会话。完成 `initialize` 和 `notifications/initialized` 后，通过 `tools/list` 读取该身份的工具及参数。用 `tools/call` 提交结构化请求。工具可见性和写入范围由角色与资源授权共同决定。

| 工具 | 用途 |
|---|---|
| `worldloom_creation_roles` | 读取角色目录与分工。 |
| `worldloom_creation_parts` | 按项目与草稿基线读取协作上下文、提交或撤回分工成果。 |
| `worldloom_director_assemble` | 由统筹组合选定的成果。 |
| `worldloom_authoring_catalog` | 按 `section` 读取 `projects`、`schema`、`native_extensions` 等目录。用 `cursor` 继续翻页。 |
| `worldloom_authoring_compose` | 读取、定义、更新作品，或访问相应的计算和分页资源。 |
| `worldloom_authoring_trial` | 读取和编辑运行世界的独立试运行。 |
| `worldloom_authoring_delivery` | 查询可用目标，创建交付、分块读取并关闭交付。 |

### 用统筹身份保存修订

1. 通过目录选取作品，取得 `draft_id` 与字符串 `expected_revision`。
2. 调用 `worldloom_authoring_compose` 的 `source` 操作。需要完整可编辑提案时传入 `query: {"format":"proposal"}`，保留返回的 `proposal` 和 `intent`。此读取不创建运行实例。
3. 在提案内修改定义或依赖，使用 `define` 传入原草稿引用、完整提案、创作意图和唯一的 `request_id`。新建作品时省略原草稿引用。
4. 后续修改使用保存结果中的新修订。同一保存请求重试时复用原请求标识。存在冲突时重新读取当前修订，处理冲突后再提交新的编辑。

### 分页资源与交互

`sample` 按指定修订和查询读取数据。大批编辑可以用 `stage_pages` 分批准备，将返回的 `stage` 作为下一批的 `query.stage`，每一批和最终提交共用同一 `request_id`。最后的 `patch_pages` 提交准备好的资源与剩余条目。各批共用同一份草稿基线。并发修改在共同基线、最新修订与本次编辑之间进行三方合并，冲突由创作者处理。

每个暂存票据都关联提交身份、草稿、修订、请求编号、对象和字段。下一批使用上一次返回的票据。收到 `stage_expired` 时，从第一批开始重新提交，保持原基线、顺序和请求编号。新的编辑使用新的请求编号。

视图通过 `/play/sdk/v1/surface.js` 使用宿主提供的[读取、工作负载和编辑接口](../apps/worldloom-client/sdk/v1/surface.d.ts)。作品负责坐标含义、资源解释、视距、材质、镜头与操作。编辑器通过 `save` 提交改动并按回执更新修订，玩家视图通过 `act` 提交行动。

`workload()` 创建可取消的读取组。`scan` 按页号和槽位顺序返回 `DataView` 块。每条记录占 16 字节，依次为小端序的无符号 32 位页号、无符号 32 位槽位和有符号 64 位值。`slots` 可指定按升序排列且互不重叠的闭区间。视图退出时释放读取组和视图独占的资源。异步创建期间如果 `signal` 已取消，也应释放已取得的资源。

### 声明原生扩展

通过[本地扩展工坊](BUILD.md#本地扩展工坊)编写、构建和安装所需扩展。在「原生扩展」中刷新本地目录并选择确切版本，或在提案的 `native_extensions` 数组中填写 `id` 与 `version`。世界包的依赖由包清单声明。视图引用使用与声明一致的 `id@version`。

扩展在 `requires` 中声明依赖。提供共享接口的扩展可在构建时通过 `API` 指定公开头文件目录。工坊使用本地已安装的确切版本提供头文件，运行时通过服务接口调用实现。新增作品和扩展各自发布，宿主按作品依赖装载。

### 创建与复用计算模型

在「模型」中指定输出对象和属性，填写数学表达式、参数、版本与计算用例。更改实现时派生新版本。保存后，有草稿读取权限的其他作品可从目录复用该计算，既有引用继续使用锁定的版本。

`proposal.computation.models` 定义计算，`bindings` 指定输入来源与结果写入位置。可用的计算及其内容标识由创作目录提供。

关系输入 `in`、`out` 按指定方向读取相邻对象并去重。`time` 表示步初时间，`const:` 引用常量，`result:` 读取同一步另一项计算的结果。同一步的依赖按拓扑顺序执行，跨步反馈读取已写入对象的属性。

每个图支持 64 个模型版本和 256 个绑定。每个表达式模型提供 1 至 16 个英文参数名和 1 至 32 组测试。表达式最长 1024 字节、256 个词元，支持十进制整数、括号、四则运算、取余、比较、逻辑非和 `条件 ? 真值 : 假值`。表达式编译为无外部调用的 WebAssembly 函数。输入和结果使用有符号 32 位整数，加减乘按 32 位回绕，除法向零取整。布尔值使用 0 和 1。文本与小数可保存和编辑，此计算接口不读取它们。

一个属性在同一步只能有一个计算写入，不能同时被自动法则改写。计算失败会拒绝整步。对已有计算图提交 `kind: "computation"` 的试运行编辑时，以 `expected` 表示当前图，以 `value` 表示完整新图。

**球面世界**可从库中选用内置模型。用同一组步初纬度、东经、航向和圆心角分别绑定 `sphere.latitude`、`sphere.longitude` 和 `sphere.bearing`。航向从正北顺时针计，三项结果一起写回即可跨经线和越极。`sphere.distance` 用半径的单位计算最短大圆距离。坐标和角度的单位均为千分之一度。

球面坐标、测地与光照计算由所选扩展提供。先安装扩展并声明依赖，再从目录选取模型。连接计算时，使用 `result:` 引用上游结果，按目录声明使用模型的 `provider`、参数和用例。

### 让玩家和 Agent 参与

打开普通作品，在「参与方式」中展开「行动与效果」，为每个行动指定作用对象、属性和一个或多个效果。要限制参与者能做的事，开启「分配角色」，在「角色与权限」中设置每个角色的代表对象、玩家或 Agent 资格、是否共享以及允许执行的行动。

未分配角色时，玩家和 Agent 共用同一对象，可以执行公开且无需参数的即时法则。启用「分配角色」后，新角色初始只能观察。新增行动也需要作者在对应角色的「允许的行动」中勾选，包括自动法则提供的「推进一步」。已有角色的授权会保留。

删除最后一条自动法则时，若「推进一步」仍被引用，工作台会列出相关角色、行动设置或重玩设置，确认后才会一并移除这些引用。

在「场景与提示」按条件显示剧情和提示，按需勾选「隐藏条件未满足的行动」。在「结局与重玩」设置结束条件，并选择结局后可执行的重玩行动。

手动行动按名称组合。例如两条都叫「送货」的法则可以同时减少库存、增加声望。按不同手动名称首次出现的顺序从 2 编号。自动法则合为 1 号推进动作。只靠选择推进的游戏可以省略 `step`，此时 `preview` 返回 `event_driven: true` 并保留初值。

通过 `gameplay` 为每个世界定义玩法。

| 字段 | 含义 |
|---|---|
| `objective` | 玩家和 Agent 都能看到的目标。 |
| `roles` | 每个角色有唯一 `id`、名称 `title`、对应对象 `actor_id`、可执行的 `rule_ids`，以及是否允许玩家 `player_allowed`、Agent `agent_allowed` 和多人共用 `shared`。独占角色对应独立对象。 |
| `actions` | 按 `rule_id` 配置说明、前置条件 `conditions`、可选目标 `targets` 和参数 `parameter`。参数由 `label`、`min`、`max` 定义。 |
| `scenes` | 按顺序声明场景的 `title`、`text` 和 `conditions`。玩家与 Agent 同时获得第一个符合条件的场景，抵达结局后不再显示。 |
| `hide_unavailable` | 开启时，当前未开放的行动从双方可选列表中隐藏。默认列出并说明暂时不可用的原因。 |
| `endings` | 按顺序检查每个结局的 `conditions`，首个满足的结局显示 `title` 与 `outcome`（`win`、`lose`、`end`）。 |
| `restart_rule_id` | 可选，仅结局后开放。角色必须拥有该行动。重开时需要恢复哪些属性由作者的法则决定。 |

条件是公开整数的比较，例如 `{"entity_id":1,"field_id":2,"op":"gte","value":3}` 表示对象 1 的属性 2 至少为 3。比较符有 `eq`、`ne`、`lt`、`lte`、`gt`、`gte`。同一列表内必须全部满足。可以用「章节」或「轮到谁」这样的属性决定下一步的选项。

行动效果的 `selector` 默认采用固定对象 `entity`，也可设为 `actor` 或 `target`。后者允许操作者从可用对象中选择，可以用 `targets` 指定候选列表。若 `add` 或 `set` 使用 `use_parameter: true`，实际数值取自参与者在允许范围内提交的整数。玩家和 Agent 使用同一套[游玩接口](RUNTIME.md#普通蓝图游玩)。

## 试玩和导出游戏

点顶栏「试玩」，工作台会在独立的本机端口启动临时世界，并另开玩家窗口。若浏览器拦截了窗口，点「打开试玩」。点「结束试玩」释放临时实例。要进入正式实例，在运行世界的「设定」中点「玩家页」，这里的行动会影响实际进度。

| 当前内容 | 试玩 | 导出或创建开局副本 |
|---|---|---|
| 作品 | 从已保存的修订或通过预览的当前设定开始。 | 可以直接导出当前开局，无须先创建运行世界。 |
| 运行世界 | 在已采用的开局上叠加当前试运行中已核对、尚未应用的明确编辑。 | 只使用已采用的开局。有待应用编辑时，点「查看改动」核对并应用，或点「使用已采用的开局」保留待应用编辑。 |

导出时选择独立游戏包或网页游戏包。发行使用已选定的开局、运行程序、玩家端和锁定依赖。玩家进度、创作凭证与试运行的模拟结果留在原工作区。

| 作者接口 | 请求 |
|---|---|
| `POST /api/v1/authoring/playtest` | 提交开局来源，返回 `id` 与可打开的本机 `url`。 |
| `POST /api/v1/authoring/playtest/close` | 用本次 `id` 结束试玩。 |
| `POST /api/v1/authoring/export-game` | 在已打开的交付上使用 `read` 读取二进制分块，或使用 `stream` 获取一次性下载票据。 |
| `POST /api/v1/authoring/download` | 用表单字段 `stream` 兑换下载票据，流式接收 ZIP。 |

新作品的开局来源为 `proposal`、`steps` 和 `preview_id`，已保存作品使用 `draft_id` 和 `expected_revision`，运行世界使用 `world_key`。导出已发行版本还可直接指定 `release_ref`。

**通过 MCP 导出**。对 `worldloom_authoring_delivery` 依次执行下列操作。

1. `targets` 返回当前可选系统。用 `open` 提交开局来源、唯一的 `request_id`、`target`（`desktop` 或 `web`）和所选 `system`，取得 `transfer_id`、`size` 和 `content_id`。
2. 用同一身份调用 `read`，提交 `transfer_id` 和从零开始的字节 `offset`。依次解码 `data_base64`，按返回的 `next_offset` 读取，直到 `done` 为真。每次读取延长十分钟有效期。
3. 下载完成或取消时用 `close` 和 `transfer_id` 释放交付。交付过期或来源变化时重新打开交付，避免拼接不同内容。

**通过浏览器下载**。使用同一交付编号向 `export-game` 提交 `op: "read"` 和字节偏移，按响应的实际字节数前移。也可提交 `op: "stream"`、`transfer_id` 和以 `.zip` 结尾的 `filename`，在 60 秒内将返回的 `stream` 值随表单提交至 `download`。

只有 `playtest` 可以在 `world_key` 之外附带 `trial` 对象。先通过[试运行接口](#与外部-agent-共用试运行)以 `intent_only: true` 打开并核对编辑，再把返回的 `draft_id`、`revision`、`confirmation_id` 分别填入 `trial.draft_id`、`trial.expected_revision`、`trial.confirmation_id`。若返回 `revision_conflict`，重新读取并核对当前编辑后再试玩。

旧实例缺少可还原的已采用开局时，接口可能返回 `opening_unavailable`。若保留了最初的发行版、世界包开局或模板，可以明确选择原始开局，提交 `world_key` 和 `original: true`。这会跳过后续编辑，不能与 `trial` 同用。

独立运行与网页部署见[游戏包使用方法](RUNTIME.md#启动游戏包)。

## 在 Studio 中编辑已有世界

选择运行实例，使用作品开放的视图与编辑操作。已有试运行时，创作面板显示当前草稿。作品的交互方式由视图和相关扩展指定。

首次编辑会打开独立试运行。环境、地形、对象属性和即时法则常量都能直接预览。「推进」试跑指定步数，「连续试跑」会重复推进，离开当前画布时暂停。「重置模拟」保留编辑并回到起点。新增编辑、撤销和重做会清除模拟进度。整宿主保存会记住编辑及撤销位置，冷启动后从恢复的原世界重建试运行。

确认应用时，宿主在最新世界状态上应用明确编辑，保留玩家进度和其余变化。模拟结果留在试运行。若编辑依赖的内容已改变，需要处理冲突项。

顶栏「工具箱」中的「世界与分支」用于选择实例。「对象关系」「空间场」「角色认知」可查看原实例，选中关系图中的对象可以定位到画布。「模型」「治理」提供能力与策略查询。

## 与外部 Agent 共用试运行

使用 `worldloom_authoring_trial` 的 `open` 操作读取 `world_key` 的活动编辑草稿。后续操作提交返回的 `draft_id` 与 `expected_revision`。每个分支共用一份活动编辑草稿。

只读取明确编辑时使用 `open` 并附 `intent_only: true`。确认应用或放弃时带回对应的 `confirmation_id`。

试运行要求目标实例的 `world:query`、`draft:edit`、`world:preview`。确认应用还需 `policy:admin` 和 `world:action`。遇到 `revision_conflict` 时重新打开当前草稿。`edit_conflict` 表示编辑依据已经变化。

## 从定义创建另一个世界

打开已保存的作品，点「创建运行世界」，按需填写实例标识。工作台会保存、校验并发布作品，再创建独立实例。可以从同一作品创建多个运行世界。要以某个运行世界的开局继续创作，在它的「设定」中点「从开局创建副本」。

可从运行世界已采用的定义和明确编辑中提取开局。游戏中形成的角色进度和局面保留在原实例。

普通蓝图可以在 `/api/v1/authoring/pipeline` 的 `preview` 或 `all` 步骤中传入 `trial_inputs` 数组，每项使用与 `act` 相同的法则参数。返回的 `trial_result` 包含逐步结果和最终实体字段。

完整定义由模式、语义配置、完整内容、确切依赖及来源操作构成。作者程序通过 C++ 接口构建和检查候选，注册后取得拥有型定义租约。[定义目录接口](api/definitions.md)

## 构建与发布

1. 安装实际使用的模式检查器与语义制品，取得确切 `VersionRef`。
2. 为概念、字段类、操作、模型和世界准备 `DefinitionBody`，引用所选版本的依赖。
3. 使用 `DefinitionCatalog::Compile` 检查候选。字段继承、行为资格和能力匹配由相应模式解释。
4. 使用 `Register` 发布单项定义，或使用 `PublishBatch` 共同发布制品、相互依赖的定义与索引。并发修订冲突时保留原目录和输出。
5. 从发布租约创建世界实例。修改定义产生新的确切版本；已有实例继续锁定原版本，版本切换按迁移契约执行。

字段、默认值、全部父类与 Trait、操作资格及效果约束见[定义目录](api/definitions.md)。查询需求、提供者、类型单位和结果映射见[完整定义运行](api/definition-runtime.md)。

## 模型绑定

原生模型通过 `NativeModelProvider` 声明实际实现制品、参数模式、依赖模型、字段需求及规则或查询能力。宿主绑定确切实现与回调，世界定义锁定选定模型和参数。模型负责领域含义与求值，目录负责共同身份和发布。

模型执行环境、开发扩展和复用要求见[模型契约](design/07-driver-algorithm-framework.md)。作者服务、MCP 和工作台的共同设计见[创作流程](design/11-command-and-creator-system.md)、[MCP 契约](design/13-mcp-and-external-agent.md)及[共同服务模式](design/17-reference-api-and-schema.md)。

## 预览与正式运行

`WorldPackagePreviewSessionFactory::CreateFromDefinition` 与 `WorldPackageGeneralRuntimeFactory::CreateFromDefinition` 使用同一完整定义解析与绑定路径。调用方分别指定实例地址、实际授权和确切提供者；成功后取得 `DefinitionRuntimeSession`。

运行、行动、保存与冷恢复见[运行接口](RUNTIME.md)。世界包的发布、安装、引用与卸载见[包接口](api/world-packages.md)。
