# WorldLoom 工程规约

本目录定义 WorldLoom 的工程需求、接口控制、参考模型与符合性目标。平台愿景和职责由[设计文档](../docs/design/00-README.md)定义，模块、算法、部署及量化预算按其对应配置实现。

平台共同契约约束授权、版本、操作身份、采用和结果来源。状态、时间、逻辑及求值方式由所选世界语义和能力声明，原生组件、向量时钟、原子反应及量化资源布局按相应参考配置解释。法则和模型变化遵循作者按类别配置的[变化采用政策](../docs/design/08-narrative-llm-system.md)。

世界定义、关系、时间与历史语义由 `docs/design/` 定义。本目录规定相应的数据布局、接口、算法、资源预算和失败处理。性能预算的负载、平台、统计方法和测量入口见[验证指南](../docs/VALIDATION.md)。

首批共同服务字段、工具参数、授权适配、操作状态和错误采用[共同接口契约 v1](../docs/design/17-reference-api-and-schema.md#共同服务契约-v1-与配置身份)及[JSON Schema](02_architecture_and_icd/schemas/worldloom-common-v1.schema.json)，语义配置、执行及保存格式由确切服务配置分别引用。

实例生命周期、多作者及多应用协作、查询触发和显式世界连接由[14 号设计](../docs/design/14-server-and-network.md)及其关联契约定义，工程承接见[外部服务需求](01_requirements/07_EXTERNAL_SERVER_FUNCTIONAL_REQS.md)和[MCP 桥接器](07_layer_x_external_lld/07_MCP_EXTERNAL_AGENT_BRIDGE_LLD.md)。实时分片、两阶段提交和客户端预测按对应参考配置采用。
