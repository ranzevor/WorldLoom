# [WorldLoom-SPEC-LLD-M05] Layer-M 高性能指标度量与同步环形采样详细设计说明书

> **文档唯一编号**：`WorldLoom-SPEC-LLD-M05`  
> **文档修订**：`v1.1.0`  
> **WorldLoom 设计依据**：`docs/design/16-observability-benchmark-security.md`, `docs/design/12-mod-plugin-world-package.md`, `docs/design/06-runtime-scheduler.md`, `docs/design/02-five-layer-architecture.md`  
> **工程依赖**：`[Ref: WorldLoom-SPEC-REQ-001 §3 FR-O01]`, `[Ref: WorldLoom-SPEC-REQ-008 §1.1, §2.1]`, `[Ref: WorldLoom-SPEC-ARCH-001 §1, §5]`, `[Ref: WorldLoom-SPEC-LLD-X01 §1~§4]`, `[Ref: WorldLoom-SPEC-LLD-M01 §1~§4]`, `[Ref: WorldLoom-SPEC-LLD-M04 §1~§4]`  

---

## 1. 指标类型与采集路径

运行指标分为计数器、瞬时仪表和耗时样本。`TelemetryMetricSamplePOD` 携带指标标识、类型、阶段、采样时刻、持续时间、数值及关联主体，按 64 字节布局并按 64 字节对齐。

采集路径为：生产者构造样本 → `SynchronizedTelemetryRing::RecordSample` 发布样本 → 读取者使用独立游标调用 `ReadBatch` → `TelemetryAggregator` 聚合 → 宿主导出监控内容。源码入口为 [metrics_telemetry.hpp](../../src/observability/include/worldloom/observability/metrics_telemetry.hpp)。

## 2. 同步环形缓冲区

`SynchronizedTelemetryRing<kCapacity>` 要求容量为非零的 2 的幂，默认 65,536 槽。样本数组占 4MiB，容器另含写游标、同步标志及对齐空间。

写入与批读共享基于 `atomic_flag` 的互斥区；竞争时等待者调用 `std::this_thread::yield()`。样本复制完成后以 release 顺序发布写游标，读取在同一互斥区内复制样本。

| 操作 | 行为 |
| --- | --- |
| `RecordSample(sample)` | 覆盖对应环槽并推进写游标；游标到达 `UINT64_MAX` 后保留现有状态 |
| `ReadBatch(cursor, output)` | 将落后游标推进到仍保留的最旧样本，将超前游标收敛到当前写游标，再复制可用样本并更新该读取游标 |
| `GetWriteCursor()` | 返回已发布的写游标 |
| `Reset()` | 在互斥区内清空样本并将写游标归零；调用方同时重置各读取游标 |

`LockFreeTelemetryRing` 是指向该同步容器的弃用兼容别名；新接入使用 `SynchronizedTelemetryRing`。

## 3. 聚合与统计

### 3.1 EWMA 与突刺记录

`TelemetryAggregator` 以 16,666 微秒初始化 EWMA，平滑系数为 0.05。初始化值是聚合状态的种子值。`ProcessSample` 对耗时类型样本按以下顺序更新：

1. 将 `duration_ns` 换算为微秒。
2. 使用更新前的 EWMA 判断突刺：样本大于其 3 倍，且大于 2,000 微秒时，增加突刺计数并记录阶段及耗时。
3. 应用 `S_new = 0.05 * duration_us + 0.95 * S_old`。

`GetEWMA`、`GetSpikeAlertCount`、`GetLastSpikeStage` 和 `GetLastSpikeDuration` 返回对应聚合状态。宿主依据突刺记录组织告警发送与处置。

### 3.2 分位数与文本导出

`ComputeQuantiles` 就地排序输入耗时数组，使用索引 `floor(p * (n - 1))` 取 P50、P90、P99，并计算最小值、最大值和平均值。空输入的结果字段为 0。

`ExportPrometheusText(total_ticks, active_entities, p99_frame_us)` 生成 Prometheus 文本：Tick 总数、活跃实体数与 P99 由调用方提供，EWMA 与突刺计数来自聚合状态。传输、定时导出和连接重试由宿主监控接入执行。

## 4. 宿主追踪与恢复接入

运行诊断记录 P50/P90/P99、负载、样本窗口和覆盖丢失量。每个指标指定单位、窗口、分位数算法、容量及并发发布方式，采样结果通过工程诊断通道交付。采集器按指标契约处理范围错误和非有限数值，并保留对应原因。

分布式追踪接入采用 W3C 兼容上下文，关联请求、规则求值、状态采用和保存阶段，保留父子关系及真实起止。宿主跨线程、异步队列与外部系统传播上下文，记录失败或取消的实际终态；OpenTelemetry OTLP 接入按选定的收集端协议编码。

巡检接入为每个任务固定不变量、对象范围、频率、工作额度及发布修订。检查对象包括唯一物件归属、资源预约、活动行动、关系端点和来源连续性。发现异常后记录违反条件与受影响操作，隔离对应任务或模型，使用获授权的补偿、候选重建或检查点恢复，经内核采用后重新检查该不变量及关联查询。

恢复记录区分隔离、修复、采用和复验结果，并保留原异常关联。业务界面接收受影响操作的状态、原因和处理动作；追踪上下文、堆栈、采样和存储诊断通过工程通道交付。

模型协作追踪关联组合角色、输入边界、实际依赖、求值组、求解方法、预算、终止原因及采用回执。多个实际原因通过独立来源引用保存，并与技术追踪关联。请求等待、模型计算、联合求解、采用、保存和交付分别统计其耗时及覆盖范围。

必要采用与恢复材料保存在对应操作及世界存储中，详细迭代轨迹、工程日志及指标样本按独立策略保留。环形样本覆盖时记录实际丢失范围。宿主按[诊断契约](../../docs/design/16-observability-benchmark-security.md)生成作者、参与者和工程视图，并由实际记录组装 `worldloom_explain_operation` 的授权解释。

恢复计划保存来源边界、实际副作用、受影响依赖、保留项、执行权限及恢复后查询。规则拒绝、定义冲突、未收敛、技术故障和结果未知使用各自阶段。恢复已保存边界、重新求值、补偿及模型迁移分别核对其真实结果和采用条件。

## 5. 负载、验证与性能目标

功能入口为 [test_metrics_and_audit.cpp](../../tests/unit/test_metrics_and_audit.cpp)。单线程用例写入 100,000 个样本并读取末尾 100 个；并发用例由 16 个线程分别写入 20,000 个样本，检查发布游标。突刺用例输入 150 帧 1,000 微秒样本、一次 5,000 微秒突刺和 20 帧恢复样本，并检查 Prometheus 文本字段。

宿主协作诊断按 [EX-MODEL-03 至 10](../../docs/design/30-contrasting-world-specifications.md#9-模型组合诊断与恢复场景)验证联合求值来源、失败范围、视图过滤、固定基线对照及缓存恢复。分别检查详细样本覆盖和必要恢复载荷缺失，核对保存边界与实际恢复结果。

性能设计保持以下目标，按[验证指南](../../docs/VALIDATION.md)固定平台、构建配置、竞争负载与统计方法后测量：

- 单次采样优化目标为 2.8 纳秒，采集预算为 3.0 纳秒；优化方向包括无锁发布、减少系统调用与零动态堆分配。
- 100 个并发生产线程负载下，吞吐目标为每秒 20,000,000 个样本。
- 常驻内存目标为 4.5MB，AddressSanitizer 内存检查要求泄漏为 0 字节。

性能记录分别给出负载、实际耗时、竞争情况、覆盖样本量及目标差值。
