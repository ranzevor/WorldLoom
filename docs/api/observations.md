# 观察与表现开发接口

## 观察投影与来源

### 3.1 进程内观察投影边界

`WorldObservationProjector::Project` 接收只读 `WorldSnapshot`、世界/分支地址、观察主体和有限字段请求，再由宿主提供的 `WorldObservationPolicy` 决定每个字段是 `KNOWN`、`UNKNOWN` 还是 `UNAVAILABLE`。结果 `WorldObservationView` 携带快照的发布修订和世界时间，使后续记忆、表现或调试工具能够知道视图对应的状态边界。

投影只在策略返回 `KNOWN` 且实体和字段确实存在时复制标量值；策略返回 `UNKNOWN` 时值保持空，不把未知误写成零值、空字符串或否定；实体或字段不存在时返回 `UNAVAILABLE`。请求地址与快照不一致、字段标识无效或重复、策略缺失/异常、策略返回非法枚举以及字段数量超限均返回明确错误。投影失败不会改写既有输出，也不会修改世界快照。

空间遮挡、视距、声学、神识和仪器模型通过宿主策略提供字段的知识状态；记忆与信念模块消费观察结果。

### 3.2 来源与通道的最小语义边界

观察字段使用可选的 `WorldObservationSource`。来源由 `DIRECT`、`DERIVED`、`REPORTED` 三类组成，并携带可扩展的 `channel_mask`、`evidence_id`、可选的观测/接收时间和 `[0,1]` 置信度。低位登记视觉、声学、嗅觉、触觉、仪器、神识、契约和转述等常见入口，高位保留给世界包自定义通道；通道位标识信息来源；知识级别与可见范围由主体策略决定。

`WorldObservationSourcePolicy` 与 `WorldObservationProjector::ProjectWithSource` 是兼容旧策略的来源感知入口。`KNOWN` 必须带有效来源，`UNKNOWN` 可以带来源而继续隐藏字段值，例如“听见声响但未识别对象”。`UNAVAILABLE` 表示目标或字段在当前快照不能提供。当前原生来源接口使用可直接比较的共同时间坐标，来源时间若同时存在，观测时刻不得晚于接收时刻。置信度必须有限且在范围内。来源元数据校验失败、策略异常或输出失败都不会修改既有视图和世界。

通用世界的来源保留实际时间域、原时刻及有效桥接版本，跨域比较遵循[时间域契约](../design/21-time-causality-model.md#2-时间域与跨域边界)。适配当前原生入口前，核对两时刻可映射至其共同坐标，原域及映射由来源存储关联保存。需要保留独立域且无法满足该入口条件时，返回具体映射需求，由具备相应时域能力的接口承接。对应设计输入见 [EX-DELIVERY-08](../design/30-contrasting-world-specifications.md#ex-delivery-08--跨域来源时间与原生映射)。

多模态感知结果通过 `worldloom::sensory::ToWorldObservationSource` 进入该边界。`ObservationEventPDU` 的四个现有模态位映射到通道掩码，证据事实编号映射到 `evidence_id`，`timestamp_tick` 映射到观测时间，融合置信度保留为来源元数据。由于 PDU 已经过融合和迟滞处理，桥接默认使用 `DERIVED`；它不替主体决定知识级别，也不把预测、记忆或转述伪装成直接世界事实。

## 表现反馈接口

当前进程内的 `WorldObservationView` 可以作为表现适配的输入：它绑定一个观察主体、世界分支、快照修订和世界时间，并逐字段标记 `KNOWN`、`UNKNOWN` 或 `UNAVAILABLE`。宿主只能把视图中允许表达的已知值映射成文字、图标、声音或其他媒介；未知字段不得被表现层当成零值、否定或“世界中没有”。地址不匹配、策略拒绝或投影失败时，不应继续播放依赖该视图的确定性结果。

来源感知观察还可以携带 `WorldObservationSource`：表现适配可据此说明线索来自视觉、声学、仪器、神识、契约或转述，并显示合适的时间和不确定性。来源属于观察语境，不能被渲染成“世界真值已确认”；`UNKNOWN` 结果可以播放“听见声响但无法辨认”等线索，但不得带出被过滤的字段值。`ToWorldObservationSource` 对现有多模态 PDU 的映射默认使用 `DERIVED`，所以融合结果仍需经过主体策略后才能成为可见反馈。

`WorldPresentationProjector` 为已采用行动提供同样的视角过滤边界。它只接受 `ActionRecord` 这样的权威历史记录，反馈中的 `WorldPresentationTruth::COMMITTED` 表示效果已经由世界运行时采用。只有策略返回 `KNOWN` 时才交付行动阶段、原因、规则、主体/目标和效果标记。`UNKNOWN` 与 `UNAVAILABLE` 保留行动身份所需的最小关联，但不携带这些细节。该投影消费已采用记录并构造过滤后的反馈，宿主可在反馈交付前使用 `WorldPresentationFeedbackDeduplicator` 过滤内存窗口内的重复项。

`WorldPresentationFeedbackDeduplicator` 记录最多 1024 条已接受的完整反馈，比较世界/分支、观察主体、行动身份、知识级别、修订、时间和可见详情。相同反馈在窗口内返回“不应再次交付”，先进先出淘汰最旧记录。`UNKNOWN` 后变为 `KNOWN`、详情或修订不同的反馈仍可交付。播放由宿主按消费记录执行，世界奖励通过裁定及原采用结果交付。窗口淘汰后重复反馈可再次交付，一次性剧情使用持久的交付身份去重。

通用订阅的[持久消费契约](../design/14-server-and-network.md#8-订阅交付与消费进度)记录确切流语境、交付项及修订、各类确认和恢复窗口。应用按[播放恢复设计](../design/29-presentation-interaction-and-immersion.md#7-持久消费与播放恢复)保存实际处理和播放阶段，跨重启读取其持久记录。一次性剧情、主动回放和后续知识揭示分别按用途及修订核对，世界奖励查询原采用结果，外部副作用查询原外部执行操作。消费记录清理需核对仍有效的重传、回放及业务去重依赖。

## 感知事件适配

当前可复用的 PDU 定义位于 `worldloom/sensory/observation_event_pdu.hpp`，与具体多模态处理算法分开。`ObservationEventPDU` 保留四种既有模态位、融合置信度、显著性、证据事实编号和产生 Tick；`worldloom/sensory/world_observation_bridge.hpp` 的 `ToWorldObservationSource` 将这些信息映射为内核 `WorldObservationSource` 的通道和来源元数据，并校验句柄、通道、数值范围及观测/接收时间顺序。多模态融合和迟滞处理后的 PDU 默认标为 `DERIVED`，不能直接使主体获得 `KNOWN`；主体策略仍需决定可见范围和知识级别。

桥接输出来源元数据，主体策略据此决定知识级别，记忆与信念由相应模块更新。自定义世界可以使用高位通道掩码表达魔法、契约或其他感知方式，仍需在世界包中声明其可回答问题、精度、阻碍和代价。
