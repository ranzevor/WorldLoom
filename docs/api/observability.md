# 运行指标、审计与宿主诊断接入

本参考面向引擎开发、测试、运维和审计接入。世界中的状态观察与异常后果见[设计契约](../design/16-observability-benchmark-security.md)。

## 1. 运行指标

`TelemetryMetricSamplePOD` 保存计数、瞬时值和耗时样本。`SynchronizedTelemetryRing` 同步发布与批量读取样本，读取者分别维护游标；覆盖时读取位置推进到仍保留的最旧样本，重置环时同时重置读取游标。

`TelemetryAggregator` 接收耗时样本，先按旧 EWMA 判断突刺，再以 0.05 的系数平滑更新。EWMA 初始种子为 16,666 微秒。分位数计算就地排序输入，并按 `floor(p * (n - 1))` 选择对应位置。

`ExportPrometheusText` 使用调用方提供的 Tick 总数、活跃实体数和 P99，以及聚合器保存的 EWMA 和突刺计数生成监控文本。布局、同步、统计和负载目标见[遥测 LLD](../../engineering_specs/08_mod_and_wasm_lld/05_METRICS_TELEMETRY_RING_BUFFER_LLD.md)。

## 2. 审计日志链

`CryptographicAuditLedger` 顺序构造 64 字节审计记录。追加时计算完整输入载荷的 SHA-256，保存其前 16 字节，再对记录前 56 字节计算 SHA-256；记录保留自身摘要的前 8 字节，下一条记录引用前序摘要的前 16 字节。

追加序号由当前账本实例维护。`Reset` 开始使用创世前缀的新链，下一次追加序号为 1。原载荷、审计流身份和持久化由宿主审计存储关联管理。

`VerifyChainIntegrity` 检查记录链并返回 `VerificationResult`，包含 `valid`、首个不匹配条目的序号和位置，以及 `error_code`。原载荷比较使用载荷存储读取的数据重新计算摘要。

结构、返回条件、载荷关联和持久化设计见[审计链 LLD](../../engineering_specs/08_mod_and_wasm_lld/06_CRYPTOGRAPHIC_AUDIT_LOG_CHAIN_LLD.md)。

## 3. 追踪、巡检与恢复接入

宿主的 W3C 追踪上下文、OpenTelemetry 导出、连续不变量巡检和异常恢复接入见[宿主追踪与恢复接入](../../engineering_specs/08_mod_and_wasm_lld/05_METRICS_TELEMETRY_RING_BUFFER_LLD.md#4-宿主追踪与恢复接入)。性能负载与统计方法见[性能规约](../../engineering_specs/10_qa_and_conformance/03_PERFORMANCE_BENCHMARK_PROFILING_SUITE.md)。
