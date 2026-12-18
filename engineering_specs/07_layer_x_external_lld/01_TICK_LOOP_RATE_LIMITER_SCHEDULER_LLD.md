# [WorldLoom-SPEC-LLD-X01] Layer-X 60Hz 权威物理循环与分层多频调度器详细设计说明书 (60Hz Master Tick Loop & Multi-Rate Scheduler - Low-Level Design)

> **文档唯一编号**：`WorldLoom-SPEC-LLD-X01`  
> **文档修订**：`v1.0.0`  
> **WorldLoom 设计依据**：`docs/design/06-runtime-scheduler.md`, `docs/design/14-server-and-network.md`, `docs/design/02-five-layer-architecture.md`, `docs/design/16-observability-benchmark-security.md`  
> **工程依赖**：`[Ref: WorldLoom-SPEC-REQ-001 §3 FR-X01]`, `[Ref: WorldLoom-SPEC-REQ-002 §2.1, §4]`, `[Ref: WorldLoom-SPEC-REQ-007 §1]`, `[Ref: WorldLoom-SPEC-REQ-008 §1.1, §2.1]`, `[Ref: WorldLoom-SPEC-ARCH-001 §1, §3, §5]`  

---

## 1. 执行目标与阶段预算

权威主循环以 60Hz 为设计目标，标称帧预算为 16,666,666 纳秒。宿主按依赖顺序调用子系统、记录阶段耗时并使用调度器的多频判定。实现入口为 [master_tick_scheduler.hpp](../../src/external/include/worldloom/external/master_tick_scheduler.hpp)。

| 阶段 | 性能预算 |
| --- | --- |
| 网络指令摄入 | 2.0 毫秒 |
| 空间感知 | 3.0 毫秒 |
| 驱动模拟 | 5.0 毫秒 |
| 内核 OCC 提交 | 2.5 毫秒 |
| 叙事与智能体 | 2.5 毫秒 |
| 网络增量广播 | 1.66 毫秒 |

多频设计保留高频物理 8.5 毫秒、中频结构 4.0 毫秒和宏观生态 1.0 毫秒的负载预算。`RecordStageDuration` 保存对应阶段的微秒值，阶段执行与预算处置由宿主调度路径组织。

## 2. 单调时钟与比例漂移补偿

`HighPrecisionRateLimiter` 使用核心单调时钟，以纳秒为时间单位。正目标帧率按 `1,000,000,000 / target_fps` 计算周期，零目标帧率使用默认 60Hz 周期。

`SyncFrameEnd(work_duration_ns)` 推进内部 Tick，计算当前累计经过时间与期望截止时间的差值，再计算等待时间：

```text
drift = elapsed_since_epoch - tick * frame_budget
sleep_target = frame_budget - work_duration_ns - drift / 2
```

等待目标超过 1.5 毫秒时，先调用标准库休眠到剩余约 1 毫秒的阶段，再轮询期望截止时刻；x86 使用 `pause`，其他平台使用 `yield`。返回值为传入工作耗时换算的微秒数。

`ResetEpoch` 重设起始时刻并将 Tick 归零；`ResetEpochAtTime` 使用调用方给定的起始时刻和 Tick，清零已记录漂移。漂移稳定性按第 6 节的性能目标测量。

## 3. 拓扑与帧上下文

`KahnDAGScheduler` 保存定长节点和邻接矩阵，`ComputeTopologicalOrder` 使用 Kahn 算法输出节点编号顺序。重复节点、非法依赖或有向环返回对应错误；宿主依据拓扑结果执行子系统。

`MasterSchedulerContextPOD` 为 64 字节、按 64 字节对齐，保存当前控制器帧数、Epoch、标称预算、漂移、上一帧工作耗时、连续超时计数、熔断等级及六个阶段耗时。

`BeginFrame` 记录帧起点、递增控制器帧数并清空阶段耗时。`EndFrame` 使用帧起点计算工作耗时；传入非零 `custom_work_ns` 时采用宿主提供的工作耗时。

## 4. 熔断等级与多频判定

`EndFrame` 先按当前微秒工作耗时和连续超时计数更新等级：

| 当前耗时 | 状态更新 |
| --- | --- |
| 大于 25,000 微秒 | 进入 `CIRCUIT_LEVEL_3_PANIC_RESET`，重锚时钟、清零漂移与连续超时计数，返回 `ERR_SCHEDULER_FRAME_OVERRUN_CRITICAL` |
| 大于 16,666 微秒且不超过紧急门槛 | 连续超时计数加一；达到 5 时进入 Level 2，达到 3 时进入 Level 1，低于门槛时保留当前等级 |
| 大于 14,000 微秒且不超过 16,666 微秒 | 连续超时计数加一，达到 3 时进入 Level 1 |
| 不超过 14,000 微秒 | 清零连续超时计数并恢复 `NORMAL` |

连续超时计数由所有超过 14,000 微秒的连续帧累加；Level 2 的更新同时要求当前帧超过 16,666 微秒。

| 判定入口 | NORMAL / Level 1 | Level 2 / Level 3 |
| --- | --- | --- |
| `ShouldRun60Hz` | 每 Tick | 每 Tick |
| `ShouldRun10Hz` | 每 6 Tick | 每 12 Tick |
| `ShouldRun0_1Hz` | 每 600 Tick | 返回 false |

粒子与低显著性 Boids 降频、非关键补丁处置和运维告警属于宿主降载集成设计。宿主按熔断等级与业务优先级执行这些动作，并记录实际恢复结果。

## 5. 失败返回与恢复接口

节点容量不足返回 `ERR_SCHEDULER_FRAME_OVERRUN_CRITICAL`；重复节点或非法依赖返回 `ERR_SCHEDULER_DAG_CYCLE_DETECTED`，拓扑排序发现环时返回同码。严重帧超时通过第 4 节的错误返回与上下文交付。

宿主根据实际时钟异常和负载结果选择 Epoch 重置、子系统降频或本次调度失败处置，使用受限运维通道报告原因与影响。

## 6. 验证夹具与性能目标

测试入口为 [test_tick_scheduler.cpp](../../tests/unit/test_tick_scheduler.cpp)。多频夹具在 600 个正常 Tick 中检查高频 600 次、中频 100 次、宏观阶段 1 次；降载夹具检查连续超时计数、当前耗时、调度判定和恢复状态。

性能目标保留 3,600 帧总耗时 `60.000 秒 ± 0.002 秒`、帧间隔 P99 抖动不超过 20 微秒，以及累计漂移中位数不超过 5 微秒。

熔断恢复集成夹具连续输入超过警戒门槛的负载，检查第 3 个连续超时帧的 Level 1 更新；宿主在后续 3 帧内通过降载将工作耗时恢复到 12 毫秒目标，并检查 `NORMAL` 恢复。单帧 20 毫秒输入、混合警戒/降级耗时和超过 25 毫秒的输入分别检查其实际状态转移。

测量按[验证指南](../../docs/VALIDATION.md)固定工作负载、时钟、平台和构建配置，分别记录工作耗时、等待周期、漂移及宿主降载结果。
