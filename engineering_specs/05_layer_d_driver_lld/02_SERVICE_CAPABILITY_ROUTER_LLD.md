# [WorldLoom-SPEC-LLD-D02] Layer-D 服务能力路由器与定长注册表详细设计说明书

> **文档唯一编号**：`WorldLoom-SPEC-LLD-D02`  
> **文档修订**：`v1.0.0`  
> **WorldLoom 设计依据**：`docs/design/07-driver-algorithm-framework.md`, `docs/design/06-runtime-scheduler.md`, `docs/design/02-five-layer-architecture.md`  
> **工程依赖**：`[Ref: WorldLoom-SPEC-REQ-001 §3 FR-D02]`, `[Ref: WorldLoom-SPEC-REQ-005 §1]`, `[Ref: WorldLoom-SPEC-REQ-008 §2.1]`, `[Ref: WorldLoom-SPEC-ARCH-001 §1, §4, §5]`, `[Ref: WorldLoom-SPEC-ICD-003 §1~§4]`, `[Ref: WorldLoom-SPEC-LLD-D01 §1~§3]`  

---

## 1. 能力标识与路由职责

`ServiceCapabilityRouter` 将标准能力标识映射到已注册驱动，并按优先级选择执行者。实现入口为 [service_router.hpp](../../src/driver/include/worldloom/driver/service_router.hpp)。

能力路由为物理、寻路与生态算法提供插件化绑定和在线替换的接入点。

| 能力 | 标识 |
| --- | --- |
| 连续碰撞检测 `CAP_PHYSICS_CCD` | `0x43434431` |
| 元胞野火 `CAP_CELLULAR_WILDFIRE` | `0x57464952` |
| 动态寻路 `CAP_DYNAMIC_NAVMESH` | `0x4E41564D` |
| 群聚运动 `CAP_BOIDS_FLOCKING` | `0x424F4944` |
| 水文流动 `CAP_HYDROLOGY_FLOW` | `0x48594452` |
| 宏观天气 `CAP_ATMOSPHERE_WEATHER` | `0x57454154` |

## 2. 定长注册表与调用边界

`ServiceCapabilityRouter<kMaxCapabilities>` 默认保存 64 个能力描述符。每个描述符为 64 字节、按 64 字节对齐，包含能力标识、当前优先级、活动驱动指针、至多 4 个候选指针及其优先级和标志。默认描述符数组占 4,096 字节；容器另含计数与对齐空间。

路由器借用驱动实例。注册期间驱动对象保持有效，注册表变更与派发之间由调用方协调同步。注册表使用定长数组，查找按已注册项线性扫描；驱动 `Step` 的耗时计入完整派发耗时。

## 3. 注册、派发与回退

| 接口 | 行为 |
| --- | --- |
| `RegisterDriver` | 新能力创建槽位并推进计数；已有能力按优先级降序插入候选，相同优先级保留先后顺序；最高优先级候选成为活动驱动 |
| `DispatchCapability` | 查找能力并调用活动驱动的 `Step(ctx, out_patches)`，返回该驱动的执行结果及其对补丁缓冲的修改 |
| `TriggerFallback` | 调用方传入失效驱动；找到该候选后将其移除，激活剩余候选中的最高优先级项 |
| `FindDescriptor` / `FindDescriptorMut` | 按能力标识查找对应描述符 |
| `Clear` | 清空注册表状态与候选引用 |

宿主检测驱动失败并调用 `TriggerFallback`，之后再按新的活动驱动派发。驱动替换、对象退役和异常处置与注册表更新保持同一调用顺序。

## 4. 失败返回与恢复

| 条件 | 返回码与状态 |
| --- | --- |
| 能力标识为零、驱动为空，或派发时能力/活动驱动不存在 | `ERR_ROUTER_CAPABILITY_NOT_FOUND`；派发未找到驱动时保留原补丁缓冲 |
| 新能力超过容器容量 | `ERR_CAPABILITY_ROUTER_SLOT_FULL`；保留现有注册表 |
| 已有能力已挂载 4 个候选 | `ERR_CAPABILITY_CANDIDATES_OVERFLOW`；拒绝新候选并保留原候选集 |
| 回退时能力不存在，或指定失效驱动未在候选集中 | `ERR_ROUTER_CAPABILITY_NOT_FOUND` |
| 回退时仅剩一个候选 | `ERR_CAPABILITY_FALLBACK_FAILED`；保留现有候选 |

调用方根据失败条件调整注册、替换驱动或处理本次能力请求，告警与调度动作通过宿主工程通道执行。

## 5. 验证夹具与性能目标

测试入口为 [test_service_router.cpp](../../tests/unit/test_service_router.cpp)。优先级夹具注册优先级 50 与 100 的两个寻路驱动，检查派发选中高优先级项；回退夹具报告该项失效，再检查后续派发选中保留的备选项。

性能设计目标保留如下：

- 读路径的优化方向为发布后无锁读取与 O(1) 能力索引，派发性能目标为单次 5 纳秒。
- 故障回退目标为 1 微秒，并在宿主 60Hz 模拟循环中维持能力调用连续性。
- 64 个能力、8 线程、1,000,000 次派发的负载目标为 5 毫秒；注册与驱动生命周期在测量前固定。
- 常驻内存目标为 1.0MB，AddressSanitizer 内存检查要求泄漏为 0 字节。

按[验证指南](../../docs/VALIDATION.md)分别记录能力查找、驱动执行、竞争与回退耗时，保留对应负载和构建配置。
