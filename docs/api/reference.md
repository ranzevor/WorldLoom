# 类型与错误参考

## 错误域

保留兼容词典列出 `ERR_CLASS_*`、`ERR_AUTHORITY_*`、`ERR_TRANSACTION_*`、`ERR_CAUSAL_*`、`ERR_MATERIALIZE_*`、`ERR_PROTOCOL_*` 六个错误域。各错误域按对应模块返回。

其中 `ERR_MASS_CONSERVATION_VIOLATION` 只适用于启用并满足前提的质量规则；不作为所有魔法世界的通用限制。事实、时钟、LOD 和能力术语的兼容边界见[设计决策](../design/31-design-decisions.md)，不得通过同名词汇假定协议已兼容。

## 观察与反馈类型

| 类型 | 含义 | 主文档 |
|---|---|---|
| WorldObservationView | 针对一个观察主体、世界分支和快照修订的字段视图；只承载该投影允许表达的结果 | [22](../design/22-epistemic-knowledge-model.md)、[17](../design/17-reference-api-and-schema.md) |
| ObservationKnowledge | 观察字段的知识状态：`KNOWN`、`UNKNOWN` 或 `UNAVAILABLE`；未知不等于不存在 | [22](../design/22-epistemic-knowledge-model.md) |
| WorldObservationSource | 观察信息的来源类型、通道掩码、证据编号、观测/接收时间和可选置信度；知识级别由主体策略决定 | [22](../design/22-epistemic-knowledge-model.md)、[17](../design/17-reference-api-and-schema.md) |
| ObservationChannelMask | 可扩展的感知通道位集合；低位登记常见视觉/声学/仪器/神识等入口，高位由世界包登记 | [10](../design/10-sensory-layer.md)、[22](../design/22-epistemic-knowledge-model.md) |
| WorldObservationSourcePolicy | 返回知识级别及来源元数据的主体感知策略；`KNOWN` 结果必须提供有效来源 | [22](../design/22-epistemic-knowledge-model.md) |
| WorldPresentationFeedback | 针对观察主体的已采用行动反馈；未知或不可用时不携带被过滤的阶段、原因或效果细节 | [29](../design/29-presentation-interaction-and-immersion.md)、[17](../design/17-reference-api-and-schema.md) |
| WorldPresentationTruth | 反馈所依据的事实状态；字段值为 `COMMITTED`，预测不视为已发生 | [29](../design/29-presentation-interaction-and-immersion.md) |

## 查询、行动状态与错误码

查询中的“已确定”“未知”“不适用”“未支持”是不同结果。未知不是否，不适用不是零值，未支持不能当作随机生成的许可。`WorldObservationKnowledge::KNOWN` 只表示本次策略允许并且快照中存在可复制的字段；`UNKNOWN` 保持值为空，`UNAVAILABLE` 表示目标或字段在该快照中不能提供。`WorldPresentationTruth::COMMITTED` 表示反馈来源是已采用的行动记录；播放与奖励由宿主处理。是否请求细化或扩展由相应策略决定。

行动常用结果包括等待、完成、拒绝、取消、中断、过期和失败。内核错误码包括 `ERR_WORLD_RULE_CONFLICT`、`ERR_WORLD_REACTION_BUDGET_EXCEEDED`、`ERR_WORLD_ACTION_STATE_CONFLICT`、`ERR_WORLD_RESERVATION_CONFLICT`、`ERR_WORLD_ACTION_NOT_FOUND`、`ERR_WORLD_REQUEST_CONFLICT`、`ERR_WORLD_SEQUENCE_EXHAUSTED`、`ERR_WORLD_CHECKPOINT_INVALID`、`ERR_WORLD_CHECKPOINT_VERSION`、`ERR_WORLD_CHECKPOINT_WRITE_FAILED`、`ERR_WORLD_EVENT_LOG_INVALID` 和 `ERR_WORLD_EVENT_LOG_TRUNCATED`；包模块错误码包括 `ERR_WORLD_DEFINITION_INVALID`、`ERR_WORLD_PACKAGE_LOCK_CONFLICT`、`ERR_WORLD_PACKAGE_LOCK_INVALID`、`ERR_WORLD_PACKAGE_LOCK_VERSION`、`ERR_WORLD_PACKAGE_LOCK_READ_FAILED`、`ERR_WORLD_PACKAGE_LOCK_WRITE_FAILED`、`ERR_WORLD_PACKAGE_PREVIEW_INVALID`、`ERR_WORLD_PACKAGE_PREVIEW_VERSION`、`ERR_WORLD_PACKAGE_PREVIEW_READ_FAILED`、`ERR_WORLD_PACKAGE_PREVIEW_WRITE_FAILED`、`ERR_WORLD_PACKAGE_DRAFT_INVALID`、`ERR_WORLD_PACKAGE_DRAFT_VERSION`、`ERR_WORLD_PACKAGE_DRAFT_READ_FAILED`、`ERR_WORLD_PACKAGE_DRAFT_WRITE_FAILED`、`ERR_WORLD_PACKAGE_PREVIEW_RUNTIME_INVALID`、`ERR_WORLD_PACKAGE_PREVIEW_RUNTIME_MISMATCH`、`ERR_WORLD_PACKAGE_PREVIEW_RUNTIME_CREATE_FAILED`、`ERR_WORLD_PACKAGE_PREVIEW_RUNTIME_BINDING_INVALID` 与 `ERR_WORLD_PACKAGE_PREVIEW_RUNTIME_BINDING_FAILED`、`ERR_WORLD_PACKAGE_DRAFT_HISTORY_EMPTY`、`ERR_WORLD_PACKAGE_RELEASE_INVALID`、`ERR_WORLD_PACKAGE_RELEASE_VERSION`、`ERR_WORLD_PACKAGE_RELEASE_READ_FAILED`、`ERR_WORLD_PACKAGE_RELEASE_WRITE_FAILED`、`ERR_WORLD_PACKAGE_RELEASE_CONTENT_MISSING`、`ERR_WORLD_PACKAGE_RELEASE_CONTENT_UNAVAILABLE`、`ERR_WORLD_PACKAGE_RELEASE_CONTENT_MISMATCH`、`ERR_WORLD_PACKAGE_RELEASE_CONTENT_INVALID`、`ERR_WORLD_OBSERVATION_INVALID`、`ERR_WORLD_OBSERVATION_POLICY_REJECTED`、`ERR_WORLD_OBSERVATION_ADDRESS_MISMATCH`、`ERR_WORLD_PRESENTATION_INVALID`、`ERR_WORLD_PRESENTATION_POLICY_REJECTED` 和 `ERR_WORLD_PRESENTATION_ADDRESS_MISMATCH`，分别用于清单/来源结构、锁定集冲突、锁定文档内容/指纹、文档版本、本地读取/写入替换失败、预览检查点结构/绑定、预览版本、预览文件读取/写入替换失败、草稿文档结构、草稿版本、草稿文件读取/写入替换失败、预览运行时请求结构、正式运行时与预览检查点元数据不一致、独立运行时复制/恢复失败、锁定包绑定缺失或结构错误、宿主绑定执行失败、作者草稿撤销/重做历史为空、发布描述结构/指纹、发布描述版本、本地发布描述读取/写入替换失败、发布描述缺少锁定条目的内容元数据、宿主内容不可用、内容大小/指纹不匹配、内容输入重复或额外、观察请求结构/策略/世界分支不匹配以及表现反馈请求/策略/世界分支不匹配；来源提供包缺失沿用 `ERR_MOD_DEPENDENCY_MISSING`。错误码在本地接口返回，线缆编码见[Spec 26 ICD](../../engineering_specs/02_architecture_and_icd/02_SPEC26_BINARY_PDU_PROTOCOL_ICD.md)。
