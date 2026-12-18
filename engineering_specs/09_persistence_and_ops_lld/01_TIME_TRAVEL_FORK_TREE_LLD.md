# [WorldLoom-SPEC-LLD-P01] Layer-P 分支描述符、字段差分与 CoW 推演集成详细设计说明书

> **文档唯一编号**：`WorldLoom-SPEC-LLD-P01`  
> **文档修订**：`v1.1.0`  
> **WorldLoom 设计依据**：`docs/design/15-persistence-replay-versioning.md`, `docs/design/21-time-causality-model.md`, `docs/design/03-kernel-world-algebra.md`  
> **工程依赖**：`[Ref: WorldLoom-SPEC-REQ-008 §1.1, §2.1]`, `[Ref: WorldLoom-SPEC-ARCH-001 §1, §5]`, `[Ref: WorldLoom-SPEC-LLD-K08 §1~§4]`, `[Ref: WorldLoom-SPEC-LLD-K05 §1~§4]`  

---

## 1. 分支模型与接口归属

分支容器按父子槽位组织记录，槽位 0 为主干。推演集成的设计目标是复用分叉时刻的稳定基线，以 CoW 页和分支差分隔离后续写入，避免复制完整世界数据：

```text
State(branch, t) = State(parent, fork_tick) ⊕ Delta(branch, fork_tick..t)
```

世界快照、CoW 页、WAL 段、因果时钟与资源回收由宿主持久化路径集成。正式世界的历史与分叉接口见[运行时参考](../../docs/api/runtime.md)。以下两个容器分别承担描述符管理与字段差分计算：

| 接口 | 职责与源码 |
| --- | --- |
| `worldloom::observability::ForkTreeManager<kMaxBranches>` | 分支描述符、推进预算、祖先链与宿主报告的脏页统计；[源码](../../src/observability/include/worldloom/observability/time_travel_fork_tree.hpp) |
| `worldloom::persistence::ForkTreeManager<kMaxBranches, kMaxDeltasPerBranch>` | 分支描述符、定长字段差分表与沿祖先链的字段求值；[源码](../../src/observability/include/worldloom/persistence/time_travel_fork_tree.hpp) |

## 2. 描述符、槽位与状态

两个接口的 `ForkBranchDescriptorPOD` 都为 64 字节、按 64 字节对齐，保存分支槽位、父槽位、分叉与当前 Tick、WAL 偏移、生命周期、脏页统计和 Tick 预算参数，保留填充为 12 字节。

默认 64 个槽位包含主干和至多 63 个子分支。槽位在修剪后可重新使用，分支身份与持久化来源的长期关联由宿主保存。

状态包括 `UNUSED`、`SIMULATING`、`FROZEN`、`MERGED` 和 `PRUNED`。描述符中的状态记录与世界快照持久化、归档和合并结果分别交付。

## 3. 描述符管理接口

`worldloom::observability::ForkTreeManager` 的 `ForkNewBranch` 接受活跃或冻结的父分支，核对 `fork_tick` 不早于父分支当前 Tick，再扫描空闲或已修剪槽位并初始化描述符；失败返回 -1。

- `AdvanceBranchTick` 检查时间不回退。子分支从分叉时刻起推进超过 `max_tick_budget` 时标记冻结并返回 false，主干豁免该预算检查。
- `RecordCoWDirtyPage` 累加宿主报告的脏页数量，并在 32 位上限处饱和。
- `FreezeBranch` 将活跃子分支标记冻结；`MarkBranchMerged` 将活跃或冻结子分支标记合并并更新活跃计数。
- `PruneBranch` 扫描子分支依赖；无依赖时标记修剪、清零脏页计数并释放描述符槽位供后续复用。
- `GetAncestorChain` 沿父编号迭代回溯，按当前分支到主干的顺序输出，受输出缓冲和槽位数约束。

`GetActiveBranchCount` 统计主干及活跃、冻结分支；标记合并后对应槽位仍保留到修剪。

## 4. 字段差分接口

`worldloom::persistence::ForkTreeManager` 的 `ForkNewBranch` 登记调用方给定的父分支和分叉 Tick，并将该槽位的差分计数归零。`StepBranchTick` 为活跃分支累加 Tick；`max_tick_budget` 作为描述符参数保存。

`RecordBranchDelta` 在当前分支记录有限浮点字段值，接受 SET 与 ADD 两类操作。同字段记录就地更新；新字段占用新槽位，容量不足返回 false。`cow_dirty_page_count` 按每 64 条差分折算。

`QueryEntityField` 收集当前分支到主干的祖先链，再从主干向子分支依次应用字段差分。基准值由调用方提供，读取的祖先差分来自容器当前记录。推演所需的稳定历史基线按第 1 节的宿主快照路径绑定。

`FreezeBranch` 阻止对应分支继续通过时钟推进和差分写入接口更新。`PruneBranch` 拒绝修剪主干和仍有子分支依赖的槽位；成功时标记修剪并清零差分计数，后续可复用该槽位。

## 5. 失败与宿主资源处理

分支创建因父分支状态、时刻检查、活跃数量或可用槽位失败时返回 -1；已有描述符保留。修剪遇到子分支依赖时，按叶到根处理各分支。

宿主将描述符与稳定世界基线、独立 WAL 和 CoW 资源关联，完成修剪后按实际资源引用回收页与日志。快照读取失败时保留原基线和失败位置，从相应持久化来源恢复后再绑定分支。

## 6. 验证夹具与性能目标

描述符接口的测试入口为 [test_time_travel_merge.cpp](../../tests/unit/test_time_travel_merge.cpp)，字段差分接口的测试入口为 [test_time_travel_and_merge.cpp](../../tests/unit/test_time_travel_and_merge.cpp)。

推演集成夹具在 Tick 1,000 绑定主干基线，在子分支更新实体字段并推进到 Tick 1,500；检查基线及主干结果保持，子分支结果体现对应差分。四级嵌套夹具检查父链和各级字段继承，修剪夹具检查子分支依赖与槽位复用。

性能设计目标为创建推演分支 5 微秒、四级继承查询 15 微秒，以及包含主干的 64 分支单帧推演总调度 0.95 毫秒；常驻内存目标为 8.0MB，AddressSanitizer 内存检查要求泄漏为 0 字节。

按[验证指南](../../docs/VALIDATION.md)分别测量描述符登记、基线绑定、字段求值、CoW 写入和资源回收，固定分支数量、数据规模、并发方式及平台。

## 7. 世界分支与宿主集成契约

上述容器服务于原生字段及描述符参考配置。世界分支创建另按[21 号契约](../../docs/design/21-time-causality-model.md#8-分支创建政策与执行语境)固定源实例、分支、状态修订、世界时间和确切定义，宿主持有稳定来源和完整必要状态。源分支后续推进使用其有效运行政策，目标读取所固定的来源边界。

作者配置目标用途、继承来源或采用指定政策及所需迁移，服务核对当前真实授权。世界行动、预约、义务及模型状态按目标语境映射，平台任务、领取租约和外部操作各自核对执行资格及已有结果。目标需要继续计算时建立对应步骤及业务身份。

稳定分支引用、容器槽位及节点所有权分别记录，槽位复用保留来源和代际映射。修剪核对活动子分支、历史、义务、成果采用及在途操作的实际引用，宿主按保留政策回收数据。恢复核对原创建操作、基线、目标配置及当前执行资格。

按 [EX-BRANCH-01 至 07](../../docs/design/30-contrasting-world-specifications.md#13-分支创建与成果采用场景)检查历史边界、源推进、政策选择、过程接续、完整语义候选和来源恢复。外部实际效果按[外部契约](../../docs/design/26-protocol-normative-specification.md#7-分支恢复与交付)另行核对。
