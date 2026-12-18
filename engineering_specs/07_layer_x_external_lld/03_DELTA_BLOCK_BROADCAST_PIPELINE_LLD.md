# [WorldLoom-SPEC-LLD-X03] Layer-X 60Hz DeltaBlock 增量广播与带宽压缩管道详细设计说明书 (60Hz DeltaBlock Broadcast & Bandwidth Compression - Low-Level Design)

> **文档唯一编号**：`WorldLoom-SPEC-LLD-X03`  
> **文档修订**：`v1.1.0`  
> **WorldLoom 设计依据**：`docs/design/14-server-and-network.md`, `docs/design/26-protocol-normative-specification.md`, `docs/design/02-five-layer-architecture.md`, `docs/design/03-kernel-world-algebra.md`  
> **工程依赖**：`[Ref: WorldLoom-SPEC-REQ-001 §3 FR-X02]`, `[Ref: WorldLoom-SPEC-REQ-007 §3]`, `[Ref: WorldLoom-SPEC-REQ-008 §1.1, §2.1]`, `[Ref: WorldLoom-SPEC-ARCH-001 §1, §5]`, `[Ref: WorldLoom-SPEC-ICD-001 §1~§4]`, `[Ref: WorldLoom-SPEC-ICD-002 §1~§3]`, `[Ref: WorldLoom-SPEC-LLD-X01 §1~§3]`, `[Ref: WorldLoom-SPEC-LLD-X02 §1~§4]`  

---

## 1. 差分重建与编码

本规格定义原生参考配置的最新状态增量管道，通用应用的事件、状态及恢复要求由[订阅契约](../../docs/design/14-server-and-network.md#8-订阅交付与消费进度)声明。状态差分按客户端的实际授权投影、确切基线及编码配置解释。

DeltaBlock 按客户端已确认的基线组织世界状态增量：

```text
State_client(t) = State_baseline(t0) ⊕ DeltaBlocks(t0..t)
```

编码、组包与共享池接口见 [deltablock_broadcast.hpp](../../src/external/include/worldloom/external/deltablock_broadcast.hpp)。

- `Quantize16` 将坐标差分裁剪到 `[-32.767, 32.767]` 米，再按 1 毫米步长四舍五入为有符号 16 位整数；`Dequantize16` 乘以 0.001 还原。非有限输入编码为 0，宿主在采集时识别该输入。
- `Quantize8` 将超出 `[-π, π]` 的角度按周期归一化，再映射并舍入到 0..255；`Dequantize8` 还原对应角度，步长约为 1.41 度。
- `VarintCodec` 提供 ZigZag 及 LEB128 的 32/64 位编解码。编码目标不足时返回 0；解码损坏或未完成时返回 0 并保留原输出值。最大编码长度分别为 5 和 10 字节。

## 2. 数据布局与发送长度

`EntityDeltaHeaderPOD` 为 12 字节，包含实体索引、代际、脏组件掩码和后续载荷长度。调用方使该长度与提供的增量字节一致。

`DeltaBlockPacketPOD` 按紧凑布局保存如下字段：

| 内容 | 字节数 |
| --- | --- |
| `Spec26Header` | 20 |
| 服务端 Tick 与客户端确认 Tick | 8 |
| 实体数与有效载荷长度 | 4 |
| 载荷数组 | 1,368 |

结构体总长为 1,400 字节，有效帧长度为 `32 + payload_bytes_len`，最大为 1,400 字节。协议帧头的载荷长度为 `12 + payload_bytes_len`。帧头字段按 Spec 26 的大端编码处理，业务字段使用该紧凑 POD 的字段布局。

## 3. 组包与共享帧池

| 接口 | 行为 |
| --- | --- |
| `InitPacket` | 清空包并写入服务端及确认 Tick |
| `TryAppendEntityDelta` | 检查 12 字节实体头与增量字节是否能装入剩余载荷；成功时复制并递增实体数，失败时保留原包 |
| `FinalizeAndSealPacket` | 检查载荷容量，发行管道实例内的序列号，填写帧头并计算帧头与有效载荷的 CRC32；返回封包结果 |
| `VerifyPacket` | 核对标识、版本、类型、长度和 CRC32，返回布尔校验结果 |
| `AllocateSharedDeltaSlice` | 从 262,144 字节帧内池分配切片，返回地址与偏移，调用方填充编码内容 |
| `GetSharedDeltaSlice` | 按已分配范围读取切片，越界返回空切片 |
| `ResetFrame` | 将已用池空间归零，后续分配复用该空间 |

宿主在授权投影、视图版本、基线及编码配置等价的客户端之间复用对应增量切片，分组依据关联实际订阅和当前授权。包载荷不足时，宿主封包并发送已完成内容，再初始化新包重试该记录。单条记录不能装入最大载荷时返回该记录的组包失败，由宿主选择对应同步路径。

## 4. 同步与失败处理

组包返回 false、切片分配失败和校验失败分别交付到宿主调用路径。接入方保留尚未发送的记录与对应客户端基线，按实际组包或编码原因重试、重新同步或拒绝损坏输入。

宿主同步设计保留客户端超过 60 帧未确认时触发全量关键帧同步的策略。Varint 解码错误与帧校验错误通过具体输入位置和客户端会话关联处理。

### 4.1 订阅及恢复适配

初始基线和后续差分按固定快照及续接范围关联，发送前核对当前订阅视图和读取资格。帧序号在管道实例内关联消息，Tick ACK 按会话契约确认状态基线。需要持久恢复时，宿主另存业务订阅、流版本、消费阶段及有效位置，增量的基线资格按其实际确认结果核对。

全量关键帧交付最新状态及其实际边界。应用同时要求完整事件时，由事件交付路径保存并核对其覆盖、重复和缺失区间，状态基线恢复与事件补取分别报告。慢接收者的状态合并、队列容量及关闭按接入契约处理，相关保留依赖按[数据生命周期](../../docs/design/32-world-runtime-persistence-contract.md#数据保留归档与删除)检查。

## 5. 功能夹具与性能目标

坐标夹具使用 `12.3456` 米和 `-4.5678` 米，量化后分别还原为 `12.346` 米和 `-4.568` 米，误差目标不超过 1 毫米，编码性能目标为 2 纳秒。

边界夹具每条记录由 12 字节实体头和 8 字节增量构成，共 20 字节。单包成功追加 68 条后有效载荷为 1,360 字节，第 69 条追加失败并保留原包；封包后的有效帧长为 1,392 字节，结构体仍为 1,400 字节。另检查满 1,368 字节载荷对应的 1,400 字节有效帧和 CRC32。

实体记录追加的性能目标为单次 10 纳秒。广播集成负载使用 1,000 个客户端、10,000 个动态实体及 60Hz 推送，单帧组包与发送分发目标为 0.45 毫秒；单客户端带宽目标为 32.5KB/s，预算为 35.0KB/s，内存检查要求泄漏为 0 字节。

负载、平台、输入分布和统计方法按[验证指南](../../docs/VALIDATION.md)固定，分别记录编码、组包、校验、池复用与实际网络分发结果。
