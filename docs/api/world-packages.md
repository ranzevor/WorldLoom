# 世界包开发接口

## 持久化与安装

当前持久化边界：进程持有的系统句柄提供互斥；安装会话在修改前刷新索引并协调临时文件恢复与保存；Windows 目录同步调用可写目录句柄上的 `FlushFileBuffers`。

安装会话边界：目标索引缺失时仍先恢复有效临时索引；索引替换后的同步或释放锁确认失败保留已可见的新内存状态，安装同时保留包文件。索引替换前失败保护旧内存并清理暂存目录。

公共持久化边界：系统文件锁、同步和同目录替换阶段由 `src/core` 统一提供；包模块转发到同一实现及锁注册表。九个 Store 共用一次获取最多一次释放的作用域，七种包文件和内核检查点共用保存阶段，事件日志保留追加政策。公开回调、错误码和 WPL1/WLD1/WPP1/WPR1/WAE1/WLR1/WIN1 等格式不变；安装索引继续按 `replaced` 处理可见状态。

场景创建边界：普通与带场景的内存/目录四个正式运行时入口共用创建核心，保留公开签名、内容加载器、诊断、binder 顺序与全部交付边界。场景和索引仍按原条件启用；`NONE`、身份分配、多包覆盖和最终值来源门禁不变。

## 目录世界包

`package.lock.json` 的 `files` 固定清单、定义目录及实际使用的内容、资产与扩展模块。宿主按校验通过的字节挂载资源，实例保存根包和传递依赖的内容标识。锁文件的可选 `dependencies` 数组使用 `package_id` 和 `content_id` 固定清单中的直接依赖。安装新版本后，恢复已有实例仍要求其记录的版本内容可用。

`definition_catalog.json` 的 `clock_policy` 可取 `realtime`、`while_subscribed` 或 `manual`。默认的 `realtime` 让世界按包的 `tick_hz` 推进。后两种分别在有订阅时推进和通过显式时间操作推进。宿主参数 `--manual-world-clock` 可用于按确定的逻辑边界调试。

包的初始采用政策可以用 `categories` 指定适用类别，并用 `AUTO_ADOPT` 或 `MANUAL_CONFIRM` 选择采用方式。宿主在首次创建对应世界范围的政策时安装这些规则。

## 字段来源与内容

字段级来源使用稳定 `field_id` 和 `source_id` 绑定，绑定还带有作者声明的局部字段指纹。当前进程内 `WorldPackageSourceExplainer::ExplainField` 要求清单、锁定条目和锁定集指纹一致，按锁定顺序返回声明包、来源提供包、来源版本和字段指纹；没有逐包内容值时，最后一个声明标记为元数据覆盖来源；有逐包内容值时，最后实际提供快照的来源标记为生效来源。依赖包先于直接覆盖包应用。DS3-PACK-18 的字段内容索引与规则实现来源索引补齐"字段值实际来自哪个包内容、规则由哪个包/定义版本提供"的作者解释；DS3-PACK-19 的 WLP1 通用包内容解析器把内容 blob 中的字段值自动提取为 `WorldPackageFieldValueSet`，作者编码由 `WorldPackageContentCodec::Encode` 提供，保持现行小端格式。

逐包来源解释以 `(field_id, 声明包, source_id)` 定位声明，再沿来源描述定位实际内容提供包及该包版本。字段值只有从同一提供包的已校验内容取得时才附在该来源上；仅有按 `field_id` 聚合的快照而存在多个来源时，不能把一个最终值复制到每个来源。场景初始值仍按锁定顺序以最后实际提供的字段快照生效；作者解释应保留各包自己的值和内容指纹，缺失值显示为未提供。旧的仅凭字段 ID 查询入口只能作单条便捷取值，不能代替完整来源链。

宿主同时请求场景配方和内容索引并提供清单时，交付前需确认每个配方引用字段的最终快照都能回指同一提供包、版本和内容指纹的索引条目。解释链不完整时，运行时和索引副产物都不交付；不请求索引的既有场景入口保持原语义。

当前实现定义 `WorldPackageFieldValueSnapshot` 与 `WorldPackageFieldValueSet`：前者把作者声明的字段“实际值”表示成统一小端编码（`kind` 枚举 7 种类型、`value_i64` 与 `value_f64_bits` 位表示、`bytes` 上限 128 字节、`value_fingerprint` 独立指纹），后者把快照按 `field_id` 索引。`WorldPackageSourceExplainer::ExplainField` 增加可选 `value_set` 参数（默认 `nullptr` 保持向后兼容），命中的字段解释附加 `has_value = true` 与 `value` 副本，未命中保持 `has_value = false`；`ComputeWorldPackageFieldValueFingerprint` 采用独立的 FNV-1a 64 位指纹，不合并到锁指纹。快照集合不写入 WPR1/WLD1/WLR1 字节布局，仍不读取完整字段内容索引或规则实现来源，容量/结构校验失败沿用 `ERR_WORLD_PACKAGE_LOCK_INVALID` + `INVALID_MANIFEST` 诊断。

## 诊断、预览与草稿

当前 `WorldPackageLockResolver` 的可选 `WorldPackageDiagnostic` 结果已经把第一批作者检查映射为结构化字段：诊断类别、错误码、包标识、关联包标识、依赖索引、来源索引、原因和修正方向。它覆盖清单结构、重复包、容量、来源提供包缺失、依赖缺失、版本冲突和循环依赖。

当前作者预览检查点由 `WorldPackagePreviewCheckpoint` 表达：它绑定非零锁定集指纹、世界/分支标识、时间域、定义版本、时间域版本、场景种子、预览修订、阶段（草稿/已锁定/已观察）和最多 128 个严格升序的保留查询标识。`WorldPackagePreviewCodec` 使用独立的 `WPP1` 魔数、版本 1、小端字段、载荷长度和轻量校验值；版本、未绑定锁指纹、身份/版本元数据、查询集合、截断、尾部和校验失败均拒绝，且解码失败不修改目标。`WorldPackagePreviewStore` 沿用同目录临时文件、关闭确认和替换边界。字段级来源绑定的元数据指纹已经纳入锁定条目的来源元数据指纹，因此解释所依据的字段声明变化会要求新的锁定指纹。

`WorldPackagePreviewRuntimeFactory` 把检查点接到一个独立的 `WorldRuntime`：它从正式运行时复制当前检查点并重绑定到检查点声明的同世界新分支，然后校验锁定指纹、世界/分支、时间域、定义版本和时间域版本。复制只发生在内存容器之间，正式运行时保持只读；规则回调不会随检查点复制，预览宿主必须按同一锁定定义重新注册。`CreateWithBindings` 还可按锁定条目顺序接收包级宿主绑定，精确校验包版本/定义版本/时间域版本，并在绑定全部成功后才交付预览运行时。`CreateWithReleaseContent` 与 `CreateWithReleaseDirectory` 分别先验证 `WPR1` 发布描述与当前锁定集，再校验宿主内存片段或目录文件的大小/指纹，把每个 `WorldPackageLoadedContent` 在锁定顺序内借给内容绑定回调；任一内容错误、绑定缺失或绑定失败都不交付候选运行时。预览运行时可继续组合现有 `WorldObservationProjector` 执行主体视角查询，查询读取预览分支快照而不改变正式分支。

这个检查点只保存作者预览的可重复场景元数据和查询入口，不直接保存完整实体、行动、规则回调、认知或表现状态；工厂会从一个正式运行时复制局部 `WorldCheckpoint`，因而预览可以在独立分支上继续行动，但不提供跨包规则加载、观察视图或预览到发布的采用。字段内容索引与规则实现来源索引由 `WorldPackageContentIndex` 相关接口提供（进程内作者元数据，不写入 WPR1/WLD1/WLR1 字节布局）；跨视角差异和发布仍需后续集成。

`WorldPackageDraft` 是当前进程内的作者草稿会话：它保留清单、单调草稿修订和最近一次成功锁定结果；新增或替换有效清单会递增修订并使旧锁定失效，非法编辑不会悄悄改变已成功锁定的草稿。会话提供 `CanUndo`/`CanRedo`、`Undo`/`Redo`：每次成功撤销或重做也生成新的单调修订，使锁定失效；撤销后产生新编辑会清空重做栈。导入文档和 `Clear` 会清空进程内历史，空历史返回 `ERR_WORLD_PACKAGE_DRAFT_HISTORY_EMPTY`。历史不写入 `WLD1`，所以读回文档后只能从当前清单开始新的编辑历史。只有重新解析成功后，草稿才能创建绑定新锁定指纹的预览检查点。多人协作由 DS3-PACK-17 `WorldPackageDraftMerger` 提供进程内三方合并入口，发布签名仍未提供。

进程内历史合计最多 128 项，新增编辑的撤销栈满额时返回 `ERR_WORLD_PACKAGE_DRAFT_INVALID` 并保留完整旧历史。`DiscardHistory` 是作者主动释放历史的入口，不改变当前清单、修订或锁定；撤销后编辑也可在额度内继续。`Clear` 返回错误码，修订耗尽时保持定义、历史与锁定，不能在相同修订清空定义。构造允许分配异常传播；正式草稿操作采用独立候选，失败保护业务输出及历史，锁定和合并诊断只在对应采用完成后交付。预览查询集合在调用期间借用，成功结果持有副本。此规则不改变 WLD1/WPP1 或运行世界版本。

三方清单采用遵循：两端语义相同取共同结果；一端等于基线取另一端；其余才使用显式冲突策略。缺失是删除候选，KEEP_LOCAL/KEEP_REMOTE 可以选择明确删除，REJECT 拒绝整次采用。完整有效元数据参与比较，依赖、来源和字段绑定按稳定标识匹配，声明重排、padding 及未使用尾部不构成变化；选中的整份清单保留作者声明顺序。未知策略在输入阶段拒绝。新增 `METADATA_CONFLICT=5`、`DELETE_MODIFY_CONFLICT=6`，旧枚举值及 WLD1 格式不变；成功诊断记录实际三端版本、选择版本与删除事实。清单按整份选择，合并后重新执行依赖锁定。

参考 `ReferenceAuthor` 同步借用定义并持有副本；初始包装配为工作区基线，不占作者的 128 项编辑额度。内容与清单历史共同采用，草稿错误码和异常均补偿内容预记，满额保留完整旧工作区。`Lock() const` 交付独立且持有内容、清单、修订和发布指纹副本的快照，后续编辑不改变已交付快照；原工作区的 `Draft().IsLocked()` 不因此改变，应从结果查询本次锁定事实。它不同于内核草稿的 `ResolveLock` 会话采用语义。准备或返回失败保护原工作区，不依赖可选返回值优化。

`WorldPackageDraftCodec`/`WorldPackageDraftStore` 提供独立的 `WLD1` 草稿文档版本 1：编码草稿标识、修订和实际清单（含依赖、来源描述与字段绑定），不编码最近锁定结果。读取会重新校验每个清单和重复标识，截断、尾部、校验值、版本或结构失败时不污染目标文档；文件仍采用同目录临时文件、关闭确认和替换边界。WLD1 保存草稿输入，安装使用 WLR1。

`WorldPackageReleaseBuilder`/`WorldPackageReleaseCodec`/`WorldPackageReleaseStore` 提供版本 1 的 `WPR1` 发布描述清单：它按锁定顺序绑定锁定条目、作者提供的包内容指纹和内容大小，并计算独立的发布指纹；缺少锁定条目的内容描述、额外描述、重复标识、篡改、截断、版本和文件替换失败都会拒绝。WPR1 保存发布元数据，内容字节由配套包文件提供。`WorldPackageReleaseContentLoader` 接收宿主提供的内存内容片段，按包标识/版本匹配并用 `ComputeWorldPackageContentFingerprint` 校验大小和指纹，成功后交付独立副本；`LoadFromDirectory` 另外按 `package-<id>-<major>.<minor>.<patch>.bin` 约定读取目录中的每个锁定内容文件，并拒绝缺失、大小/指纹不匹配或未声明文件；缺失、重复、额外或不匹配的片段均拒绝。`CreateWithReleaseContent` 和 `CreateWithReleaseDirectory` 分别把已校验的宿主内存片段或目录副本交给按包声明的内容绑定回调，回调只在创建候选预览运行时期间借用内容，不得把引用保存到回调外。

## 拥有内容和宿主资源的预览会话

旧 `WorldPackagePreviewRuntimeFactory` 的内容绑定仍只在回调期间借用内容；需要让规则、模型或表现资源依赖内容长期存续时，使用 `WorldPackagePreviewSessionFactory` 创建拥有型会话。本契约不把不允许保存的旧引用自动延寿。

`WorldPackagePreviewSessionBinding` 的回调接收独立 `WorldRuntime`、`WorldPackagePreviewContentLease`、`WorldPackagePreviewResourceScope` 和错误文本输出。内容租约拥有只读 `WorldPackageLoadedContent`，可以按值保存在规则或宿主资源中。会话保存不可变发布描述副本，运行时租约通过 `ReleaseDocument()` 查询本次预览所用的确切锁定及内容指纹；创建返回后，输入片段、绑定表、发布描述和目录文件可由作者释放或修改，不改变已经交付的会话。

| 操作 | 生命周期要求 |
|---|---|
| 创建候选 | 验证全部元数据、内容和绑定声明后，复制当前正式世界为同世界独立分支，再按锁定顺序绑定；完整成功才交付输出 |
| 登记资源 | 宿主取得资源后立即把 RAII 所有者交给 `Retain`；登记失败由局部所有者释放资源，不能等绑定成功后才登记 |
| 绑定失败 | 返回错误或抛异常都销毁候选运行时、逆登记顺序释放会话所持资源，最后释放内容；已有输出保持原身份和行为 |
| 取得运行时 | `AcquireRuntime()` 返回拥有完整候选状态的 `RuntimeLease`；宿主在整个调用期间持有它，不能仅取裸引用后释放租约 |
| 关闭或替换 | `Close()` 不再交付新租约；已有租约继续有效，最后租约释放才清理状态；成功替换旧会话也遵循此规则 |
| 释放状态 | 先销毁运行时及规则闭包，再显式逆序释放登记资源，最后释放内容；不能依赖容器元素的默认析构次序 |

资源登记持有共享所有权；外部共享者可使资源或内容在会话关闭后继续存活，因此这里承诺释放会话所持所有权，而非强制析构所有外部对象。资源析构不得抛异常，登记顺序须由宿主按资源依赖安排。资源作用域只在同步绑定回调期间可用，不得保存它的引用或在回调返回后登记。规则不得捕获拥有该规则的完整运行时租约，否则会形成所有权循环。

会话不可复制或移动，以 `unique_ptr` 交付。在同一存活会话上，`AcquireRuntime` 和 `Close` 互斥同步，状态清理在锁外执行；会话对象的析构、工厂替换输出和其他线程借用须由宿主另行同步。租约保证存续，不替代世界运行时本身的并发结算和修订约束。关闭不取消租约内已经开始或随后发起的操作，宿主若要求停止动作，需先停止分发，再释放租约。

`WorldPackagePreviewSessionDiagnostic` 保留失败阶段、可定位时的包标识、原始错误码与原因；无法归属单包的校验失败用包标识 0。只有纳入会话资源所有权的部分可自动清理，回调任意捕获的外部状态、全局注册和文件操作仍由宿主处理。

会话从当前正式世界复制状态和历史；丢弃时释放其独立运行时与资源挂载。

## 通用包运行时

§5.1 的拥有型预览会话仍是从正式运行时复制而来；本契约把 `WorldPackageGeneralRuntimeFactory::CreateWithReleaseContent` / `CreateWithReleaseDirectory` 接到**正式** `WorldRuntime`：不从任何既有正式运行时复制、不产生独立分支，宿主一旦交付即接管。

`WorldPackageGeneralRuntimeAddress` 携带宿主提供的 `world_id`、`branch_id`、`time_domain`、`definition_version`、`time_domain_version` 与 `initial_time`；`WorldPackageGeneralRuntimeBinding` 复用 §5.1 的内容绑定形状（`package_id` + `SemVerVersionPOD` + `definition_version` + `time_domain_version` + `binder`），但 binder 语义是"写入正式运行时"。阶段枚举直接沿用 `WorldPackagePreviewSessionStage` 五级（`NONE`/`VALIDATION`/`CONTENT_LOADING`/`RUNTIME_CREATION`/`BINDING`/`DELIVERY`），不新造重复枚举。

| 操作 | 生命周期要求 |
|---|---|
| 校验正式地址 | `world_id`、`branch_id`、`time_domain`、`definition_version`、`time_domain_version` 任一为 0，或 `initial_time` 超过 i64 最大值，即 `ERR_WORLD_PACKAGE_GENERAL_RUNTIME_ADDRESS_INVALID` |
| 校验发布描述 | `detail::ValidateReleaseDocument` 先 `WorldPackageReleaseCodec::Encode` 校验文档字节合法；条目数与 bindings 数一致、每条绑定元数据与对应锁定条目 `(package_id, version, definition_version, time_domain_version)` 一致、无重复包 id、无零 fingerprint；失败 → `ERR_WORLD_PACKAGE_GENERAL_RUNTIME_DOCUMENT_REJECTED` |
| 加载内容 | 复用 `WorldPackageReleaseContentLoader::Load` / `LoadFromDirectory`，按 `(package_id, version, fingerprint, size)` 全量校验；篡改字节或大小不匹配 → `ERR_WORLD_PACKAGE_GENERAL_RUNTIME_CONTENT_REJECTED` |
| 构造候选 | 用宿主 `address` 构造全新空 `WorldRuntime`；不从任何既有正式运行时复制；`GetRevision() == 0` |
| 绑定 | 遍历 `document.entries` 顺序调用 `binding.binder(*candidate, loaded_content, error_message)`；即便 `bindings` 输入顺序颠倒，回调仍按锁定顺序进入；binder 返回非 `SUCCESS` 或抛异常 → `ERR_WORLD_PACKAGE_GENERAL_RUNTIME_BINDER_FAILED` |
| 交付 | 全部成功后 `*output = std::move(candidate)`；任一阶段失败时 `*output` 保持原身份（默认 `unique_ptr` 未初始化），诊断记录到 `diagnostics_out` |

`MarkFail` 阶段失败记录函数接受可选 `original_code` 参数：默认 `SUCCESS` 时诊断的 `original_code` 回退为顶层 `code`；binder 路径传入 `binding_result` 保留 binder 实际返回码；异常路径传入 `ERR_WORLD_PACKAGE_GENERAL_RUNTIME_BINDER_FAILED`。

宿主通过 `unique_ptr<WorldRuntime>` 持有交付后的运行时；绑定所需的跨生命周期资源由回调保留共享所有权，存活到最后一次运行时使用结束。

## 包与依赖锁定

`worldloom::package::WorldPackageLockResolver` 提供 P4 的最小作者检查闭环：清单声明包角色、SemVer 版本、依赖约束、定义版本、时间域版本和可追溯的来源描述（来源标识、类型、提供包、来源版本及声明指纹）；字段绑定声明稳定字段、来源声明和局部字段指纹。解析器以稳定包标识排序后求解依赖闭包，验证来源提供包存在，输出确定的锁定顺序，并可通过 `ComputeWorldPackageSourceDescriptorFingerprint`、`ComputeWorldPackageSourceMetadataFingerprint` 和 `ComputeWorldPackageLockFingerprint` 计算固定小端元数据指纹；后者会纳入字段级绑定。`WorldPackageSourceExplainer::ExplainField` 在清单、锁定条目和锁指纹一致时返回字段的声明包、提供包、版本、来源类型及当前覆盖来源。解析失败可同时取得 `WorldPackageDiagnostic`，定位到包、关联包以及依赖/来源索引。`WorldPackageLockCodec` 以版本 2 将已经解析的锁定顺序、条目元数据、来源元数据指纹和锁指纹编码为版本化小端文档，并在恢复前验证长度、校验值、条目唯一性和指纹。`WorldPackageLockStore` 先写同目录临时文件，关闭并确认写入后再替换目标；回执区分编码、写入和替换完成。`WorldPackageDraftCodec`/`WorldPackageDraftStore` 以版本 1 保存作者草稿输入，读取时重新校验清单且不恢复锁定结果。

`WorldPackageReleaseBuilder`/`WorldPackageReleaseCodec`/`WorldPackageReleaseStore` 将锁定顺序、包内容指纹和大小编码成版本 1 `WPR1` 发布描述清单，但不读取内容字节。`WorldPackageReleaseContentLoader` 既可在进程内接收宿主内容片段，也可按稳定文件名从本地目录读取，并在交付独立副本前校验大小/指纹；`WorldPackagePreviewRuntimeFactory::CreateWithReleaseContent` 和 `CreateWithReleaseDirectory` 在同一锁定指纹和版本边界下分别校验内存片段或目录内容，再按锁定顺序把副本交给候选预览运行时的包级绑定回调，绑定成功后才交付运行时。规则加载使用包级绑定回调，资产通过资源挂载接口加载。`WorldPackagePreviewCodec` 和 `WorldPackagePreviewStore` 另外保存绑定锁定指纹的作者预览元数据及保留查询集。缺失依赖、来源提供包缺失、版本不满足、循环依赖、重复标识和非法清单均返回诊断结果，失败时不覆盖已有锁定输出。

## 作者记录与采用

作者证据台账（`WorldPackageAuthorEvidence`、Builder、Codec、Store）使用 WAE1 家族的 24 字节头，当前写入 schema 2。完整请求包含主体、目标、参数、时间、修订前置、幂等键、请求种类及长行动阶段，来源结果阶段单独记录。类型化差异保留真实前后值与存在标记，整数差可表示时才附加 delta；不再把 TEXT 或类型变化当作整数。schema 1 仅显式重建旧固定请求策略，并保留来源版本和结果阶段未知标记。所有修改入口遵守冻结；冻结前校验整份文档可编码且不超过 512 KiB。迁移计划允许同版本或单独升级，来源与记录一致、目标不得降级。

作者证据采用（`AdoptTo`、`CommitAuthorAdoption`）在当前正式边界重新验证并提交完整记录请求。宿主提供已锁定发布/依赖指纹，入口验证证据身份、来源版本及正式检查点；独立候选借用同版本规则模板，可由安装器注册规则，调用者 fork 与正式状态均不参与重放。长行动身份显式映射，缓存只接受相同意图。准备结果是完整状态、行动、预约、事件、回执与序列，标量补丁仅为可选诊断；TEXT 采用保留类型化值。版本变化必须显式迁移并安装目标规则，迁移自行产生正确版本且保留行动历史；非空验收列表必须由宿主执行真实查询。正式提交核对来源实例、完整检查点及规则/恢复代数，拒绝陈旧覆盖、规则变化和重复使用同一准备令牌。失败保留旧交付及输入运行时。

## 包安装、场景与来源索引

`WorldPackageGeneralRuntimeFactory::CreateWithReleaseContent` / `CreateWithReleaseDirectory` 从 `WPR1` 发布描述启动一个**正式** `WorldRuntime`：不从任何既有正式运行时复制、不产生独立分支；`WorldPackageGeneralRuntimeAddress` 由宿主提供 `world_id`、`branch_id`、`time_domain`、`definition_version`、`time_domain_version` 与 `initial_time`；`detail::ValidateReleaseDocument` 先 `WorldPackageReleaseCodec::Encode` 校验文档字节，再校验条目数与 bindings 数一致、每条绑定元数据与对应锁定条目一致、无重复包 id、无零 fingerprint；`WorldPackageReleaseContentLoader::Load` / `LoadFromDirectory` 按 `(package_id, version, fingerprint, size)` 全量校验内容；`RUNTIME_CREATION` 阶段构造全新空 `WorldRuntime`；`BINDING` 阶段按 `document.entries` 锁定顺序调用 binder；`DELIVERY` 阶段交付 `unique_ptr<WorldRuntime>`，失败时 `*output` 保持原身份并写入 `WorldPackageGeneralRuntimeDiagnostic`。阶段枚举复用 `WorldPackagePreviewSessionStage`；`MarkFail` 接受可选 `original_code` 保留 binder 实际返回码。内容绑定回调在候选创建期间借用内容；需要继续使用的内容由宿主或规则闭包持有其副本。

`WorldPackageResourceMount` 与 `WorldPackageInstallableBundleCodec` / `WorldPackageInstallableBundleStore` 提供进程内资源索引和单文件安装单元：前者把 `(package_id, version)` 为键的 `shared_ptr<const WorldPackageLoadedContent>` 登记为进程内包级索引，与 LLD-M03 描述的 mmap/LZ4/Zstd 流式字节级 VFS 是两条独立接口，不共享字节布局与错误码；后者以 `WLR1` 24 字节小端头部把 `WPR1` 编码后的发布描述与每个内容 blob 打包成单文件安装单元，宿主通过 `Decode` → 提取 `document` 与 blob 切片 → `CreateWithReleaseContent` → 在 binder 内可选挂载到 `WorldPackageResourceMount` 的流程复用既有正式运行时入口。安装与卸载使用 `WorldPackageInstallSession`，字段内容解析使用 `WorldPackageContentParser::Parse`；安装单元文件的读取与临时文件恢复由 `WorldPackageInstallableBundleStore` 处理。

`WorldPackageInstallSession` 提供安装根目录 + 单个 `.install-index` 索引文件的进程内句柄。`OpenOrCreate` / `Install` / `Uninstall` / `ListInstalled` / `LoadBundle` 五个动作向宿主暴露 WLR1 bundle 到文件系统状态的映射。`WIN1` schema 2 的索引头为 24 字节，条目为 28 字节；`index_fingerprint` 拆成两个 `u32` 存储以绕过 MSVC x86-64 对 `u64` 字段的额外 padding，索引自身校验与 `WPR1` 的 `release_fingerprint` 不共享。子目录命名 `package_<id>_v<major>.<minor>.<patch>`，同一 bundle 装多包时每个包独立子目录，各自写一份相同 bundle 副本，这是“目录 + 单索引”布局的代价。`Install` 校验 magic/schema/entry_count 一致性，逐条查 `(package_id, version)` 无重复，校验失败时拒绝本次安装；`Uninstall` 和 `LoadBundle` 的失败边界由对应公开错误码约束。宿主通过 `LoadBundle` 与正式运行时入口组合加载；引用计数通过安装会话的引用接口管理。

完整包运行时与场景加载由 `WorldPackageGeneralRuntimeFactory::CreateWithReleaseContentAndScene` / `CreateWithReleaseDirectoryAndScene` 提供：可选场景配方 `WorldPackageSceneRecipe` 从 WLP1 快照池写入初始实体与字段值，可选副产物 `WorldPackageFieldContentIndex` 由宿主通过入口尾部 `std::span<const WorldPackageManifest> manifests = {}` 传入已解析的清单；空 span 保持空索引占位，非空时通过 `BuildFieldContentIndex` 生成索引。

`WorldPackageGeneralRuntimeFactory::CreateWithReleaseContentAndScene` / `CreateWithReleaseDirectoryAndScene` 提供以下场景加载契约：在既有 `CreateWithReleaseContent` / `CreateWithReleaseDirectory` 基础上追加可选 `WorldPackageSceneRecipe`（进程内结构，不引入持久化 Codec / Store、签名、网络传输或跨进程同步）与可选 `WorldPackageFieldContentIndex` 副産品指针；`scene_recipe == nullptr` 或 `entities.empty()` 时行为等同既有入口保持向后兼容。`WorldPackageSceneEntitySpec` / `WorldPackageSceneRecipe` / `WorldPackageSceneLoadDiagnostic` 三个结构定义于 `world_package_general_runtime.hpp` 工厂类之前；`kWorldPackageMaxSceneEntities = 64` 与 `kWorldPackageMaxFieldValueBytes = 128` 两条容量上限。`WorldPackagePreviewSessionStage` 追加 `SCENE_LOADING` 阶段位于 `BINDING` 与 `DELIVERY` 之间；预览会话不使用该阶段。快照 → `PropertyValue` 映射：`NONE` 跳过、`INTEGER` / `ENUM` → `SIGNED_INTEGER` (i64)、`REAL` → `REAL` (f64 via bit reinterpretation)、`BOOLEAN` → `BOOLEAN` (i64 != 0)、`STRING` → `TEXT`、`BYTES` 拒绝（`PropertyValue` 不支持不透明字节）。`field_content_index` 副产物路径：`*AndScene` 入口尾部追加 `std::span<const WorldPackageManifest> manifests = {}`；manifests 为空 span 时保留空索引占位（`entries.clear()`），非空时从 `document.entries[i].lock_entry` 派生 lock_entries、以 `document.entries` 作 release_entries 调 `BuildFieldContentIndex` 生成来源元数据，再从逐包 WLP1 快照按提供包/版本/字段附值（失败原样返回其错误码，`output` 保持传入状态）。场景加载失败时销毁候选运行时，保留原有运行时输出和字段内容索引；成功后才交付创建结果。七个错误码 `ERR_WORLD_PACKAGE_SCENE_ENTITY_CAPACITY_EXCEEDED` / `_ENTITY_DUPLICATE` / `_FIELD_CAPACITY_EXCEEDED` / `_FIELD_MISSING` / `_FIELD_TYPE_UNSUPPORTED` / `_FIELD_ID_OUT_OF_RANGE` / `_ENTITY_CREATE_FAILED`（`0x000010E6`–`0x000010EC`）。

包文档保存回执提供 `synced_file` / `synced_dir`，分别记录临时文件同步和父目录同步结果。替换后的父目录同步失败返回 `ERR_WORLD_PERSISTENCE_SYNC_FAILED`；此时 `synced_file == true && replaced == true && synced_dir == false`，目标文件保留已经可见的新内容。

默认跨进程文件锁由 `src/core` 持有系统句柄：Windows 使用独占打开的 `CreateFileW`（`OPEN_ALWAYS`），POSIX 使用 `open` 与 `flock`。进程退出后系统释放锁，锁文件继续保留；文件的存在与内容不作为占用判据。`SaveToFile` 在打开临时文件前获取 `.lock`，保存回执的 `lock_acquired` / `lock_released` 分别记录获取与释放结果，`recovered` 在保存回执中保持 false。

包文档的 `LoadFromFile` 处理残留 `.tmp` 的校验与恢复，安装会话的 `OpenOrCreate` 复用索引恢复路径。`ERR_WORLD_PACKAGE_INSTALL_LOCK_ACQUIRE_FAILED` / `ERR_WORLD_PACKAGE_INSTALL_LOCK_RELEASE_FAILED` / `ERR_WORLD_PACKAGE_INSTALL_RECOVERY_FAILED` 分别表示锁获取、锁释放与恢复失败。内核检查点和事件日志的恢复规则见[持久化接口](persistence.md)。

`WorldPackageInstallSession` 使用引用计数：`WorldPackageInstalledEntry` 含 `u32 ref_count`，WIN1 schema 2 条目为 28 字节，schema 1 被显式拒绝且不自动迁移。`AcquireReference` / `ReleaseReference` 按单个 `(package_id, version)` 修改计数，上限为 64，拒绝下溢；修改时持有安装会话锁，刷新磁盘索引后写回。索引替换前的写回失败回滚内存，替换后的同步或释放确认失败保留已经可见的新计数。`GetReferenceCount` 返回本会话缓存中的计数，未安装条目返回 0；读取磁盘条目使用 `ListInstalled`。`Uninstall` 在 `ref_count > 0` 时返回 `ERR_WORLD_PACKAGE_INSTALL_SESSION_IN_USE`，不修改子目录或索引。引用由宿主显式维护，不由 `WorldPackageLockResolver` 自动填充。

`WorldPackageDraftMerger` 提供内存三方合并：纯函数入口 `Merge(base, local, remote, strategy, output_manifests, output_diagnostics, error_message, diagnostic)` 计算清单并集与逐 `package_id` 诊断，不修改入参，也不写入 WLD1。冲突策略为 `KEEP_LOCAL` / `KEEP_REMOTE` / `REJECT`，诊断区分版本、依赖、字段来源和角色冲突。前置校验覆盖 schema、draft id、重复包、容量和清单结构；REJECT 冲突保护旧输出，选择一侧时记录供宿主界面展示。`WorldPackageDraft` 的 `MergeRemoteDocument` 提交合并结果并沿用 `ImportDocument` 的清空历史语义，`MergeRemoteDocumentDryRun` 只返回候选。该接口不提供网络传输、签名、跨进程同步或独立合并历史。

`WorldPackageContentIndex` 提供字段内容索引与规则实现来源：`BuildFieldContentIndex` 从清单、锁定条目、发布条目和值集合构造稳定排序的进程内作者元数据索引，容量和缺失来源以明确错误码拒绝；`BuildRuleSourceIndex` 登记规则来源并拒绝零值或重复规则。`WorldPackageSourceExplainer::ExplainField` 可附加命中的内容索引元数据。索引只保存规则句柄值，不持有 kernel 层 `RuleDefinition` 指针；两个索引不写入 WPR1/WLD1/WLR1，生命周期由宿主控制。
`WorldPackageContentParser::Parse` 消费已加载内容 blob 的 WLP1 容器并输出 `WorldPackageFieldValueSet`。WLP1 头部含 magic、schema、entry_count 与头指纹；字段条目含字段、类型、可选值指纹、载荷长度和小端载荷。容量、类型、布尔值、截断、重复字段与候选采用均有明确拒绝边界；失败保护旧输出。WLP1 表达包字段内容。

## 内容编码与安装引用

`WorldPackageContentCodec::Encode`，写入现行 WLP1 schema 1 的 20B 头和 20B 条目。逐字段编码小端数据，支持七种字段值、真实负数/实数位表示与含 NUL 的字节，拒绝无效类型/布尔、非有限实数、重复/零字段、不相干载荷和超容量；每份最多 64 字段，每项字节最多 128B。完整候选成功后交换输出，旧输出在失败时保留；现行场景依然拒绝 BYTES 作为内核属性。

安装引用新增 `AcquireReferenceWithReceipt` 与 `ReleaseReferenceWithReceipt`，交付 `WorldPackageInstallReferenceReceipt`。旧错误码方法签名保持，WIN1 schema 2 字节布局不变。回执在独占安装锁内读取并报告 `count_before`、`count_after`、`count_known`、`applied` 和错误码；`applied` 只表示本次索引替换可见，刷盘或锁释放确认仍由错误码表示。拒绝及替换前失败不递增/递减；替换后确认失败仍报告已发生的修改。`GetReferenceCount` 是实例缓存，不能在共享目录中通过两次缓存差异推断本次操作是否生效。

参考作者、本地宿主及两个内容包位于当前源码树。宿主按明确修改回执保管和核销自身引用，关闭确认失败后的重试不释放另一个活跃会话；构造候选失败保护既有交付。单个组件由单所有者调用，不同会话通过安装锁共享目录。两世界完整主规格中的时域、义务、物化与感知按[领域设计](../design/00-README.md)定义。

## 安装目录所有权与失败清理

`Install` 的失败基线为持锁刷新成功后的磁盘索引，陈旧实例缓存可以在刷新时更新。新包的完整发布清单、内容指纹、条目对应、64项总容量、候选索引和所有拥有路径均在目录副作用前准备；只完成布局编码不能替代完整包验证。

包目标目录须由本次单次原生创建成功取得。既有未索引目录或文件拒绝并保留，创建成功后立即无分配登记；包保存失败时当前目录及此前全部新目录进入逆序清理。清理不重新拼接路径，一项删除失败仍尝试其余目录，返回回滚失败且保留待清理事实。

安装索引确认替换后，无抛出保留新目录及对应内存候选；后续目录同步、锁释放或诊断分配失败保留已采用状态并返回实际确认错误。索引替换前失败保持刷新后的原索引并清理本次目录。WIN1 schema2、WLR1和既有错误码保持。

## 发布与安装

通用 API 提供依赖与清单校验、单调草稿修订、锁定失效、Undo/Redo、隔离预览、证据与采用、来源绑定、发布、内容核对、安装索引、引用计数及挂载。完整定义的编译、发布及实例创建见[创作接口](../AUTHORING.md)。

GWL1、WPR1、WLR1、WIN1、GAE 各自版本化。安装 bundle 检查 u64 声明大小与 u32 实际条目、聚合容量、连续偏移、内容指纹和完整长度。来源元数据指纹不能冒充来源资产字节校验。

Install 和引用修改持真实跨进程会话锁并刷新索引。Uninstall 拒绝仍被引用的包，先准备及替换新索引，再清理无引用目录。替换前失败保留原索引与可加载 bundle；替换后同步确认失败保留新索引及目录供核证；清理失败可留下孤立目录，不能恢复指向已删除内容的旧索引。LoadBundle 验证独立候选后才交付输出。

异常退出后的引用不会自动过期。先停止使用者并核查磁盘及会话，再决定核销。清理孤立目录须持会话锁、确认索引无引用并保留恢复副本；当前无后台自动 GC。

WasmSandboxInstance 管理内存、页增长、燃料和宿主导入校验；字节码执行由宿主执行器适配。

执行配置及检查范围由[模型执行契约](../design/07-driver-algorithm-framework.md#10-执行环境与故障边界)声明，宿主调用绑定实际读取、文件、网络及工具权限。内存及燃油辅助接口、字节码引擎执行、进程故障隔离和世界采用分别交付其真实结果。使用[运行学习能力](../design/07-driver-algorithm-framework.md#9-运行中的学习与自适应)的模型按契约保存学习状态修订、来源和更新边界，替换及恢复核对实际状态和当前资格。
