# WorldLoom 设计契约

WorldLoom 是通用世界构建与演化平台。设计从创作意图、世界含义、持续演化和应用需求出发，定义可扩展的概念、模型、构建、运行、参与与积累能力。

愿景与原则由 01 号文档定义，平台职责和参考模块映射由 02 号文档定义，各主题正文维护对应世界语义。`engineering_specs/` 将设计落实为工程接口和具体运行配置，工程指南说明当前实现范围。验证方法按新创作和应用需求扩展，参考场景提供可重现的具体输入与预期。

工程入口见[架构](../ARCHITECTURE.md)、[创作](../AUTHORING.md)、[运行](../RUNTIME.md)和[兼容](../COMPATIBILITY.md)。

## 设计层级与适用范围

| 层级 | 定义的内容 | 主文档 |
|---|---|---|
| 产品愿景 | 创作、演化、协作与应用的目标 | [01](01-vision-and-principles.md) |
| 平台共同契约 | 授权语境、版本引用、操作身份、采用结果及来源 | [02](02-five-layer-architecture.md)、[20](20-world-meta-model.md#8-平台记录世界语义与应用视图) |
| 世界语义与能力 | 概念、法则、状态解释、时间、知识、模型及演化政策 | [07](07-driver-algorithm-framework.md)、[08](08-narrative-llm-system.md)、[20 至 24](20-world-meta-model.md) |
| 参考配置与场景 | 具体求值方式、阶段、表示、参数与预期轨迹 | [30](30-contrasting-world-specifications.md)及对应工程规格 |

每条要求按其对象和范围解释。世界选择确切语义配置及能力，参考配置承担其声明的求值和兼容要求，平台共同契约维护真实授权、版本与结果关联。状态解释、阶段和默认政策的变化通过相应版本及采用流程表达。

## 设计导航

- [01. 核心愿景与设计原则](01-vision-and-principles.md)
- [02. 平台架构与参考模块映射](02-five-layer-architecture.md)
- [03. 内核状态与变换概览](03-kernel-world-algebra.md)
- [04. 类定义、组合与谱系概览](04-world-class-evolution.md)
- [05. 具象化配置概览](05-world-materialization.md)
- [06. 运行节奏与调度概览](06-runtime-scheduler.md)
- [07. 领域模型与多模型协作](07-driver-algorithm-framework.md)
- [08. 生成、持续演化与变化采用](08-narrative-llm-system.md)
- [09. 角色与心智概览](09-character-and-agent-system.md)
- [10. 感知通道概览](10-sensory-layer.md)
- [11. 创作意图、任务与完成判据](11-command-and-creator-system.md)
- [12. 世界包、组合与作者工作流](12-mod-plugin-world-package.md)
- [13. MCP 创作、模型开发与世界参与](13-mcp-and-external-agent.md)
- [14. 世界服务、应用协作与跨世界连接](14-server-and-network.md)
- [15. 保存、恢复与版本概览](15-persistence-replay-versioning.md)
- [16. 世界诊断、来源与异常恢复](16-observability-benchmark-security.md)
- [17. 概念映射与共同接口契约](17-reference-api-and-schema.md)
- [20. 世界元模型与世界定义](20-world-meta-model.md)
- [21. 世界状态、时间与历史](21-time-causality-model.md)
- [22. 角色、行动与知识](22-epistemic-knowledge-model.md)
- [23. 具象化、因果保留与一致性](23-materialization-consistency-model.md)
- [24. 规则执行、组合与裁定](24-rule-constraint-authority-model.md)
- [25. 世界关系与图视图概览](25-unified-world-graph-model.md)
- [26. 外部交互与协议语义](26-protocol-normative-specification.md)
- [27. 世界组合与符合性检查](27-world-composition-and-conformance.md)
- [28. 规范术语与编号注册表](28-normative-glossary-and-registries.md)
- [29. 表现、交互与沉浸体验](29-presentation-interaction-and-immersion.md)
- [30. 世界构建与演化验证规格](30-contrasting-world-specifications.md)
- [32. 世界保存、恢复与数据生命周期](32-world-runtime-persistence-contract.md)

[实施边界](18-reference-implementation-roadmap.md) · [能力矩阵](19-engine-function-matrix.md) · [设计决策](31-design-decisions.md)
