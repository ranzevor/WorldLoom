# 世界运行接口

WorldLoom 的运行所有者持有状态、关系、行动、时间及已采用历史。领域模型读取快照并提出候选，运行时在相应规则与约束下采用结果。

## 从完整定义创建

调用方提供完整定义租约和 `NativeRuntimeContext`，其中包含实例地址、模型采用授权及确切原生提供者。正式创建使用 `WorldPackageGeneralRuntimeFactory::CreateFromDefinition`，预览使用 `WorldPackagePreviewSessionFactory::CreateFromDefinition`。失败保留原会话。[定义与模型绑定](api/definition-runtime.md)

## 行动、推进与查询

`DefinitionRuntimeSession` 提供：

- `Snapshot` 和 `Checkpoint`：读取当前边界及可恢复状态。
- `SubmitAction`：提交即时行动。
- `StartLongAction` 和 `AdvanceLongAction`：启动并推进进行中的行动。
- `AdvanceModel`：按指定模型推进至目标世界时间。
- `Query` 和 `QueryCapability`：使用确切模型或类型化能力读取结果。

请求身份、修订、行动阶段、预约和回执按[运行时契约](api/runtime.md)处理。字段及操作约束、模型验证和规则绑定核对在候选采用前完成。重复请求沿原业务键核对原结果。

当前原生关系世界模式使用版本化定义中的实体与字段集合。定义、执行配置和状态表示的改变按相应迁移契约接续。

## 保存与恢复

`Save` 返回拥有型保存字节，包含完整定义目录、世界引用及检查点。`RestoreFromDefinition` 在独立目录和候选运行时中恢复；宿主安装确切模式检查器与提供者。缺失版本、损坏内容及绑定不符阻止本次交付，原会话保持。

检查点保存已采用状态、事件、进行中行动、预约、回执及关系来源。磁盘写入、同步和替换由持久化层承担。[完整定义保存](api/definition-runtime.md#保存及恢复)

## 官方平台宿主（`worldloom_host`）

`apps/worldloom-host/` 提供领域中立的官方平台宿主守护进程 `worldloom_host`，与 `apps/worldloom-host/studio/` 中的官方前端 **WorldLoom Studio** 一并安装（`bin/worldloom_host`、`share/WorldLoom/studio/`），统一承载：

- `GET/POST /api/v1/*`：作者工作台、蓝图实例化、实时检查（支持 `perspective=author|actor` 视角过滤与 `observer_entity` 脱敏）、关系断言/撤销、实体与字段操作、推进与行动、分支对比、WLC1 二进制检查点保存/恢复、策略引导/审查/采纳、Wasm 扩展求值及本地数据目录持久化。
- `WS /ws`：RFC 6455 WebSocket 实时事件推送。
- `POST /mcp` 提供当前身份可用的工具。独立的[创作角色入口](AUTHORING.md#工作台和外部-agent-的共同接口)可通过 Streamable HTTP 或 stdio 使用。

## 启动游戏包

**独立游戏包**　解压到同一个目录，在 Windows 上双击 `开始游戏.exe`，Linux 主机导出的桌面版运行 `./开始游戏`。程序会在本机选择空闲端口，用系统浏览器打开玩家页。进入游戏后，从菜单保存或退出。关闭浏览器标签页会保留本机服务，仍可通过游戏菜单或控制台 Ctrl+C 退出。

**网页游戏包**　解压到服务器上，运行与服务器系统匹配的程序。可分发的服务端取决于工作台安装的运行时，具体命令见包内「使用说明.txt」。默认绑定本机端口 8080。在 Windows 使用 `.\worldloom_server.exe`，在 Linux 使用 `./worldloom_server`。浏览器访问 [本机玩家页](http://127.0.0.1:8080/play/)。要让其他人进入同一局，可以让已有网关转发页面、`/api/`、`/mcp` 和 `/ws` 的 WebSocket，也可以用 `--host 0.0.0.0 --port 8080` 在自己的局域网提供服务。

桌面存档按游戏分别放在用户数据目录下的 `WorldLoom/Games`，网页服务器默认使用包目录下的 `saves`。用 `--data-dir` 可改存档根目录。每个进程只打开自己的存档，使用昵称恢复玩家和队友的角色。不同玩家应使用不同昵称。游戏包采用昵称身份，不包含账号系统。支持 `--no-browser` 和 `--port 0`。

`GET /api/v1/game` 告诉玩家页当前是游玩大厅、临时试玩、独立游戏或网页服务。单游戏会返回固定的 `world_key`、标题、说明和存档能力。正式游戏用玩家身份向 `POST /api/v1/game/save` 提交空对象保存。独立游戏还支持 `POST /api/v1/game/quit` 保存并退出。临时试玩不写存档。

## 普通蓝图游玩

从工作台打开运行世界，选「设定 → 玩家页」，或直接打开 `/play/`，用玩家昵称进入游玩大厅后选择世界。这两种入口都进入正式实例。若要体验尚未应用的编辑，请用[独立试玩窗口](AUTHORING.md#试玩和导出游戏)。试玩从开局和已核对的编辑开始，不带入玩家进度或试运行的模拟结果。

参与角色和共享规则由作品的 `gameplay` 声明。玩家选择可用角色，也可为 Agent 分配允许协作的席位。接管玩家身份需要玩家授权。

可在「关系图」和「对象名录」之间切换。名录支持按对象、属性或关系搜索，也可以只看当前行动允许的目标。切换视图时保留选区和已填参数。玩家或队友执行「推进一步」时，普通自动法则和[计算模型](AUTHORING.md#创建与复用计算模型)使用同一个步初状态，共同成功后才写入世界。

普通对象视图使用播放器的视图接口。自定义表现由作品声明版本化的扩展入口。播放器按作品配置挂载视图并传入已授权的数据和行动接口。视图关闭时释放订阅和资源。

按角色选择行动、配置目标或指定职责。可先查看计划，再执行一步或持续履行职责。无可操作角色时以观察视角进入。

`POST /api/v1/play/blueprint` 使用 `world_key` 定位世界。`status` 获取局面，`join` 通过 `role_id` 加入或改选，`leave` 离开角色，`act` 提交当前修订下的一项选择。

返回的 `roles` 标明是否允许玩家或 Agent、是否共享、能否入座。`choices` 和 `companion_choices` 分别列出玩家与队友的选择。使用当前 `available` 的 `rule_id`，根据 `requires_target` 和 `parameter` 传入 `target` 与 `parameters`。编号和整数参数可以用十进制字符串。`changes` 列出本次行动引起的可见数值变化。`ending` 非空时，仅能执行作者分配的重玩行动。遇到 `revision_conflict` 时重新读取局面再决定。

游玩 Agent 使用玩家身份通过 `/mcp` 调用 `worldloom_play_agent`。用 `status` 获取当前局面，`join` 选择角色。`prepare` 根据授权视图和交互补充行动参数，`plan` 根据结构化目标或职责规划，`act` 执行选定行动。提交时保留当前 `world_key`、`expected_revision` 与角色引用。

`leave` 让队友离开。接管期间使用 `mode: "takeover"`、玩家角色的 `choices` 与本次 `lease_id`。用 `release` 归还控制，或由玩家按 **Esc** 收回。没有配置 `gameplay` 的蓝图使用共享席位，只开放可公开执行且无需自定义参数的即时声明式法则。作者可在「参与方式」开启[角色分配](AUTHORING.md#让玩家和-agent-参与)。

## 作品视图与分页数据

播放器按作品的 `native_extensions` 声明加载已安装的扩展及其依赖。视图通过公开 SDK 获取可见范围内的数据。资源查询由工作负载标识关联，切换视图时可以取消旧任务。已送达宿主的写入按回执决定提交结果。

## 模块使用与设计

安装与链接见[构建指南](BUILD.md)。创作、扩展和参与角色见[创作指南](AUTHORING.md)。
