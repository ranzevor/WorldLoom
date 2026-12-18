# [WorldLoom-SPEC-REQ-001] 工程需求与核心不变量 (Engineering Requirements and Core Invariants)

本文按稳定编号定义 WorldLoom 的工程契约及参考配置需求。通用世界构建与演化的平台定位、能力扩展和应用接入由[设计总览](../../docs/design/00-README.md)和[设计决策](../../docs/design/31-design-decisions.md)定义。

> **文档唯一编号**：`WorldLoom-SPEC-REQ-001`
> **文档修订**：`v1.2.0`
> **WorldLoom 设计依据**：`docs/design/00-README.md` 至 `docs/design/32-world-runtime-persistence-contract.md`

---

## 1. 工程需求分类

本规约落实世界设计契约。60Hz、二维连续空间、生理动机和特定数值求解器属于所声明的参考运行配置，各世界按其法则选择相应模型。模型开发、MCP 创作及生成内容采用分别遵循[模型契约](../../docs/design/07-driver-algorithm-framework.md)、[MCP 契约](../../docs/design/13-mcp-and-external-agent.md)和[生成契约](../../docs/design/08-narrative-llm-system.md)。

- **`AXIOM-xxx` (Formal Mathematical Axioms)**：工程模型的形式化约束与系统不变量；
- **`FR-Kxx` (Kernel World Algebra)**：Layer-K 有限世界代数、句柄生命周期、Sparse-Set 存储、C3 继承、OCC 并发与具象化方程；
- **`FR-Nxx` (Narrative & Cognitive Agent)**：Layer-N 模态认知图谱、情境记忆衰减、GOAP 规划、MSNT 叙事树与自然语言类编译器；
- **`FR-Dxx` (Driver & Environment)**：Layer-D 物理环境驱动、双缓冲元胞微气候、Minkowski CCD 碰撞、NavMesh A* 与 Boids 群聚；
- **`FR-Sxx` (Sensory Perception)**：Layer-S 空间感知、视锥多边形裁剪、BVH 射线求交 LOS 遮挡与声学距离平方反比衰减；
- **`FR-Xxx` (External & Dedicated Server)**：Layer-X 60Hz 权威服务端主循环、空间兴趣管理 QuadTree、客户端预测重放 (CSP) 与 MCP 端点；
- **`FR-Pxx` (Protocol Specification)**：Spec 26 二进制协议数据单元（20 字节定长 Packed 帧头、CRC32 校验与零拷贝切片）；
- **`FR-Mxx` (Modding & Ecosystem)**：Spec 12 SemVer 拓扑排序、分层 VFS 覆盖与 WASM 燃油配额沙箱；
- **`FR-Oxx` (Observability & Security)**：Spec 16 延迟直方图、W3C TraceSpan 分布式调用链与 SHA-256 密码学防篡改审计链；
- **`NFR-xxx` (Non-Functional Requirements)**：量化硬件级帧时间（16.66ms）、内存配额（256MB）、网络带宽（128KB/s）与 0ms GC 停顿。

---

## 2. 形式化约束与适用模型

下列编号分别约束相应模型及执行边界，世界通过定义和能力选择其适用配置。平台记录、世界语义与应用视图按[共同边界](../../docs/design/20-world-meta-model.md#8-平台记录世界语义与应用视图)关联。

| 编号 | 适用对象 |
|---|---|
| AXIOM-001、002 | 原生组件状态模型及完整依赖独立的变换 |
| AXIOM-003 | 启用相应守恒量与表示转换的领域模型 |
| AXIOM-004 | 分布式参考协议的执行依赖和采用记录 |
| AXIOM-005 | 所选认知模型的声称、信念及世界结果采用边界 |
| AXIOM-006 | 采用约束收紧的类与 Trait 定义模式 |
| AXIOM-007 | 原生模块所有权及对应协议边界 |

### AXIOM-001: 有限世界代数封闭性公理 (Finite World Algebra Closure)
- **形式化数学定义**：
  原生组件参考模型的状态空间 $W$ 使用以下有限表示。
  $$W = \langle E, C, R, F, \Phi, \mathcal{H}, \mathcal{R} \rangle$$
  其中：
  - $E \subset \mathbb{N} \times \mathbb{N}$：代数实体句柄空间，每个实体 $e = \langle \text{index}, \text{generation} \rangle$ 对应唯一非负整数对；
  - $C: E \times \text{CompTypeId} \to \text{CompData}$：组件分列稀疏-稠密存储映射函数；
  - $R \subset E \times E \times \text{RelTypeId} \times \text{Props}$：有向加权关系超图，记录实体间拓扑联系；
  - $F: \text{FieldId} \to \text{SchemaDef}$：字段模式定义与取值空间约束映射；
  - $\Phi \subset \text{Subject} \times \text{Predicate} \times \text{Value} \times \text{Scope} \times \text{Rev}$：带世界、分支、对象、时域、时刻和定义版本的状态命题与历史来源（FactStore）；
  - $\mathcal{H} = [T_1, T_2, \dots, T_k]$：分支内按发布顺序追加的因果事务日志序列；
  - $\mathcal{R} \in \mathbb{N}$：分支内单调递增的状态修订。
  在固定定义和已记录输入下，合法原子状态变换 $T \in \mathcal{T}$ 为该模型状态空间上的确定性自映射 $T: W \to W$。
- **公理约束**：
  $$\forall w \in W, \forall T \in \mathcal{T}, \quad T(w) \in W \quad \land \quad \text{Undefined}(T(w)) = \emptyset$$
  世界状态在任意合法算子作用下保持代数封闭，严禁产生未定义的悬垂指针、类型未绑定字段或未受约束的局部突变。
- **设计依据**：`docs/design/01-vision-and-principles.md §2`, `docs/design/03-kernel-world-algebra.md §1`, `docs/design/20-world-meta-model.md §2`。
- **设计映射**：[05_THREE_TIER_STATE_DERIVATION_ENGINE_LLD.md](../03_layer_k_kernel_lld/05_THREE_TIER_STATE_DERIVATION_ENGINE_LLD.md)。
- **验证场景**：`TC-AXIOM-01`（在真实内存数据结构中执行 10,000 次复合变换算子，校验状态空间封闭性）。

---

### AXIOM-002 · 独立变换在声明投影上的交换性
- **形式化数学定义**：
  依赖空间 $\mathcal{U}$ 包含组件字段，以及模型声明的查询、关系、共享约束、身份分配、随机输入和后续事件依赖。原生字段地址使用 $E \times \text{CompTypeId} \times \text{FieldId}$ 表示。
  变换的完整作用域为其读取与写入依赖的并集。
  $$\text{Scope}(T_k) = \text{ReadSet}(T_k) \cup \text{WriteSet}(T_k) \subset \mathcal{U}$$
- **交换条件与结果**：
  在相同固定输入、完整作用域独立且所声明投影 $\pi$ 中的变换可独立分解时，要求
  $$\pi(T_1(T_2(w))) = \pi(T_2(T_1(w)))$$
  若投影状态为 $(a,b,r)$，两个变换分别为 $(f(a),b,r)$ 和 $(a,g(b),r)$，则两种顺序均得到 $(f(a),g(b),r)$。平台采用顺序及来源按各自记录解释，比较范围由投影声明。
- **设计依据**：`docs/design/03-kernel-world-algebra.md §3`, `docs/design/24-rule-constraint-authority-model.md §3`。
- **设计映射**：`03_layer_k_kernel_lld/06_OCC_TRANSACTION_ENGINE_LLD.md`。
- **验证场景**：`TC-AXIOM-02`（固定输入和完整依赖，比较独立变换在声明投影上的结果，另检查采用记录和来源。增加共享资源或派生查询依赖时，按相应冲突及顺序政策处理）。

---

### AXIOM-003: 具象化空间质量积分守恒公理 (Integral Mass Conservation)
- **形式化数学定义**：
  设世界物理空间为拓扑流形 $X$。定义开子集 $U \subseteq X$ 上的全域质量测度泛函为：
  $$\mathcal{M}(U, t) = \sum_{e \in \text{M4}(U, t)} \text{Mass}(e) + \int_{U} \rho_{\text{M1}}(x, t) \, dx$$
  其中 $\rho_{\text{M1}}(x, t)$ 为 M1 权威抽象状态的连续质量/人口密度分布场，$e \in \text{M4}(U, t)$ 为当前区域内处于 M4 活跃状态的离散实体集合。
- **守恒不变量**：
  对启用质量守恒法则的模型，在连续演化、升格算子（Refine: $M1 \to M4$）与降级算子（Abstract: $M4 \to M1$）变换中，若无边界通量或模型声明的源汇，质量泛函满足严格时间常数性：
  $$\forall t_1 < t_2, \quad \mathcal{M}(X, t_1) \equiv \mathcal{M}(X, t_2)$$
- **设计依据**：`docs/design/05-world-materialization.md §2`, `docs/design/23-materialization-consistency-model.md §2`。
- **设计映射**：[07_M1_ODE_DIFF_SOLVER_LLD.md](../03_layer_k_kernel_lld/07_M1_ODE_DIFF_SOLVER_LLD.md)。
- **验证场景**：`TC-AXIOM-03`（执行 1,000 次往返 Refine 与 Abstract 具象化转换，断言全域质量差额 $\Delta \mathcal{M} = 0.0$）。

---

### AXIOM-004: 因果偏序集与光锥单调性公理 (Causal Poset Monotonicity)
- **形式化数学定义**：
  该参考协议的执行事件集合 $\mathcal{E}$ 与执行依赖 $\prec$ 构成严格偏序集 $\langle \mathcal{E}, \prec \rangle$，世界内因果关系由其语义模型另行解释。
  协议采用 $k$ 个参与节点的向量时钟 $V: \mathcal{E} \to \mathbb{N}^k$，完整记录本地执行与消息依赖，并要求其判定满足
  $$a \prec b \iff V(a) < V(b) \iff (\forall i, V(a)[i] \le V(b)[i]) \land (\exists j, V(a)[j] < V(b)[j])$$
- **单调不可逆约束**：
  参考配置的分支状态修订随采用递增，采用日志追加其操作、版本和来源。世界回溯或历史解释变化形成新的采用记录。异步结果重新检查其依赖、有效期、授权及政策，再按配置采用、重新求值或拒绝。
- **设计依据**：`docs/design/06-runtime-scheduler.md §2`, `docs/design/21-time-causality-model.md §1`。
- **设计映射**：`02_architecture_and_icd/08_DISTRIBUTED_SHARDING_TOPOLOGY_ICD.md`。
- **验证场景**：`TC-AXIOM-04`（构造因果倒流与迟到冲突事务，断言系统精确触发 `ERR_CAUSAL_DEPENDENCY_INVALIDATED` 拦截）。

---

### AXIOM-005: 真实与认知正交物理隔离公理 (Truth/Epistemic Orthogonality)
- **形式化数学定义**：
  设世界客观物理事实库为 $\Phi \subset \text{Facts}$，主体 $i$ 的认知信念图谱为 $\mathcal{B}_i = \{ \langle \phi, c \rangle \mid \phi \in \text{Claims}, c \in [0.0, 1.0] \}$。
- **物理隔离约束**：
  $$\text{Write}(\mathcal{B}_i) \cap \text{Write}(\Phi) = \emptyset$$
  主体对白按声称事件处理，观察、记忆、推理与交流按所选心智模型更新 $\mathcal{B}_i$。观察携带来源、语境、精度及有效期，其与信念的冲突由心智模型处理。生成式输出分别进入作者提案、角色意图、表达或世界补全路径，世界状态经相应规则和采用政策更新。授权的生成内容可以在检查后成为新世界事实，并保留其采用来源。
- **设计依据**：`docs/design/01-vision-and-principles.md §2`, `docs/design/08-narrative-llm-system.md §2`, `docs/design/22-epistemic-knowledge-model.md §1`。
- **设计映射**：[01_EPISTEMIC_BELIEF_GRAPH_LLD.md](../04_layer_n_narrative_lld/01_EPISTEMIC_BELIEF_GRAPH_LLD.md)。
- **验证场景**：`TC-AXIOM-05`（NPC 连续表达 100 条虚假声称，所声称对象的实际状态保持原值，交流事件及认知变化按模型记录。再以事实叙述和世界补全模式提交对应内容，检查各自来源、约束及采用结果）。

---

### AXIOM-006: 约束收紧子类型公理 (Constraint Subtyping Invariant)
- **形式化数学定义**：
  设类 $C_{\text{sub}}$ 的全部适用父类与 Trait 来源为集合 $\{C_{p1}, C_{p2}, \dots, C_{pn}\}$，各来源均绑定确切修订。对于被重写字段 $f$，各来源定义对应类型与单位下的合法取值域 $\Omega(C_{pk}.f)$。
- **区间收紧公理**：
  $$\Omega(C_{\text{sub}}.f) \subseteq \bigcap_{k=1}^n \Omega(C_{pk}.f)$$
  子类重写字段的取值约束必须为全部父类及 Trait 约束交集的子集，同时校验字段类型、单位与行为要求。父类与 Trait 按确切修订解析。
- **设计依据**：`docs/design/04-world-class-evolution.md §3`, `docs/design/24-rule-constraint-authority-model.md §2`。
- **设计映射**：`03_layer_k_kernel_lld/04_CLASS_REVISION_C3_MRO_REGISTRY_LLD.md`。
- **验证场景**：`TC-AXIOM-06`（动态注册试图放大字段取值区间的子类 ClassRevision，断言注册被精确阻断并抛出 `ERR_CONSTRAINT_VIOLATION`）。

---

### AXIOM-007: 模块所有权与协议边界 (Module Ownership and Protocol Boundaries)
- **形式化定义**：
  - 权威世界状态由内核运行所有者修改；其他模块取得带修订和读取范围的不可变视图。
  - 模型返回候选效果，心智与玩家提交行动意图，内核按前置条件和规则共同裁定并采用。
  - 进程内接口使用类型化值、只读切片或明确寿命的借用；跨进程的 Spec 26 帧按 ICD-001、ICD-002 传输。
  - 源码依赖、单次结算的阶段顺序与跨周期的观察/行动反馈分别建模；阶段依赖成环时拒绝该配置，后续行动按正常规则进入新结算。
- **设计依据**：[五层职责](../../docs/design/02-five-layer-architecture.md)、[外部交互](../../docs/design/26-protocol-normative-specification.md)。
- **设计映射**：[系统架构](../02_architecture_and_icd/01_HIGH_LEVEL_ARCHITECTURE_HLD.md)、[协议 ICD](../02_architecture_and_icd/02_SPEC26_BINARY_PDU_PROTOCOL_ICD.md)。
- **验证场景**：`TC-PROTO-01` 检查可变状态的所有者、借用寿命、候选采用及实际传输边界；合法的观察—决策—后续行动循环保持可用。

---

## 3. 全量子系统功能需求深度原子规格 (Functional Requirements - FR)

### 3.1 Layer-K (Kernel) 功能需求规格

#### FR-K01: 64位世代代数句柄分配管理 (Generational Index Handle System)
- **输入参数**：`AllocateHandle()` / `FreeHandle(EntityHandle handle)`。
- **状态转移逻辑**：
  - 分配：从连续数组 `free_list_` 弹出可用槽位 `index`，置 `alive_[index] = true`，返回 `EntityHandle{index, generations_[index]}`；
  - 释放：校验 `IsValid(handle)`。若合法，置 `alive_[index] = false`，执行代数自增 `generations_[index]++`，将 `index` 压回 `free_list_`。
- **前置/后置条件**：前置条件为句柄索引合法；后置条件为已释放句柄在后续任意访问时校验 `handle.generation == generations_[handle.index]` 恒为 `false`。
- **时间/空间复杂度**：分配 $O(1)$，释放 $O(1)$，校验 $O(1)$；空间开销严格为每个槽位 8 字节。
- **错误分发**：无效句柄操作立即抛出 `ERR_HANDLE_INVALID`。
- **LLD 映射**：`03_layer_k_kernel_lld/01_GENERATIONAL_HANDLE_ALLOCATOR_LLD.md`。
- **验证场景**：`TC-K-01`。

#### FR-K02: Sparse-Set ECS 分列密集内存存储 (Sparse-Set Storage)
- **输入参数**：`EmplaceComponent(EntityHandle handle, ComponentData data)` / `RemoveComponent(EntityHandle handle)`。
- **内存布局规格**：
  - `sparse_`: 稀疏索引数组，以 `handle.index` 为寻址键，存储 Dense 数组下标；
  - `dense_handles_`: 连续存储活跃实体索引；
  - `dense_data_`: 连续存储真实 POD 组件数据，内存强制按 64 字节 Cache-Line 严格对齐（`alignas(64)`）。
- **删除逻辑**：采用末尾交换删除算法（Swap-and-Pop），将 `dense_data_` 末尾元素移动至被删除槽位，更新对应的 `sparse_` 映射，保证密集数组无内存空洞。
- **LLD 映射**：`03_layer_k_kernel_lld/02_SPARSE_SET_ECS_STORAGE_LLD.md`。
- **验证场景**：`TC-K-02`。

#### FR-K03: 双向 CSR 关系超图存储结构 (Bi-Directional CSR Graph)
- **输入参数**：`AddRelation(EntityHandle src, EntityHandle dst, RelTypeId rel, Props props)`。
- **存储拓扑**：分别维护出边压缩稀疏行（Out-CSR）与入边压缩稀疏行（In-CSR）。
- **性能规格**：查询实体的全部出边与入边拓扑关系时间复杂度严格为 $O(1)$，内存空间连续压缩无指针开销。
- **LLD 映射**：`03_layer_k_kernel_lld/03_CSR_RELATION_GRAPH_STORAGE_LLD.md`。
- **验证场景**：`TC-K-03`。

#### FR-K04: 不可变类谱系与版本管理 (ClassRevision Registry)
- **输入参数**：`RegisterClassRevision(ClassRevisionDef def)`。
- **不可变性规格**：类定义按规范化编码计算 SHA-256 内容标识，覆盖父类与 Trait 的确切修订、字段值、约束、继承顺序和行为绑定。注册时核对同一标识的内容一致性。历史定义保持可解析，新定义由实例迁移或新建流程采用，语义见[类定义契约](../../docs/design/04-world-class-evolution.md)。
- **LLD 映射**：`03_layer_k_kernel_lld/04_CLASS_REVISION_C3_MRO_REGISTRY_LLD.md`。
- **验证场景**：`TC-K-04`。

#### FR-K05: C3 超类线性化 MRO 拓扑解析算法 (C3 Linearization Algorithm)
- **输入参数**：待解析类定义 $C$ 及其直接父类列表 $[P_1, P_2, \dots, P_n]$。
- **算法实现规格**：
  $$L(C) = [C] + \text{Merge}(L(P_1), L(P_2), \dots, L(P_n), [P_1, P_2, \dots, P_n])$$
  在合并序列中，挑选未出现在任何其他列表尾部的首元素提取加入解析列表。遇到无法消除的继承环路或多义性冲突时，阻断注册并抛出 `ERR_CLASS_INCONSISTENT_HIERARCHY`。
- **LLD 映射**：`03_layer_k_kernel_lld/04_CLASS_REVISION_C3_MRO_REGISTRY_LLD.md`。
- **验证场景**：`TC-AXIOM-03`。

#### FR-K06: 实体状态三层直和推导算子 (Tri-Layer State Derivation)
- **输入参数**：`GetEffectiveComponent(EntityHandle e, CompTypeId comp_id)`。
- **状态演算公式**：
  $$State(e, C) = \left( ClassRevision(e).Defaults(C) \oplus \bigoplus_{t \in Traits} Trait(t).Defaults(C) \right) \oplus LocalDelta(e, C)$$
- **覆盖规则**：实体仅持久化不可变 `ClassRevisionId` 与自身的 `LocalDelta` 稀疏覆盖字典，三层直和在读取时无锁计算，实现类版本升级与实体状态完美解耦。
- **LLD 映射**：[05_THREE_TIER_STATE_DERIVATION_ENGINE_LLD.md](../03_layer_k_kernel_lld/05_THREE_TIER_STATE_DERIVATION_ENGINE_LLD.md)。
- **验证场景**：`TC-K-05`。

#### FR-K07: OCC 乐观并发事务引擎 (OCC Transaction Engine)
- **输入参数**：`SubmitTransaction(Transaction tx)`，其中 `tx = { base_rev, read_set, write_set, patches }`。
- **冲突校验规格**：
  1. 使用 64 位 Bloom Filter 位图快速预筛 `read_set` 与 `(base_rev, current_rev]` 历史写集合的交集；
  2. 若位图命中，进一步执行细粒度 `(EntityIndex, CompTypeId, FieldId)` 坐标比对；
  3. 发生写写冲突时原子回滚并返回 `ERR_TRANSACTION_CONFLICT_STALE_READ`；
  4. 无冲突时原子应用 `patches` 并推进 `WorldRevision`。
- **LLD 映射**：`03_layer_k_kernel_lld/06_OCC_TRANSACTION_ENGINE_LLD.md`。
- **验证场景**：`TC-AXIOM-02`。

#### FR-K08: M1 权威宏观常微分方程组求解 (Authoritative Abstract ODEs)
- **输入参数**：区域连续状态向量 $\vec{y}(t) = [P(t), W(t), F(t)]^T$（人口、水文、资源）。
- **微分动力系统**：
  $$\frac{d\vec{y}}{dt} = \vec{f}(t, \vec{y}) = \begin{bmatrix} r P \left(1 - \frac{P}{K}\right) - m F \ -k_w W + Q_{in} \ \max\left(0, \frac{P}{W} - \sigma\right) \end{bmatrix}$$
- **求解算法**：采用 4 阶经典 Runge-Kutta (RK4) 连续数值积分器以 0.1Hz 周期确定性向前步进，单次计算耗时严格 $\le 2.0\text{ms}$。
- **LLD 映射**：[07_M1_ODE_DIFF_SOLVER_LLD.md](../03_layer_k_kernel_lld/07_M1_ODE_DIFF_SOLVER_LLD.md)。
- **验证场景**：`TC-K-06`。

#### FR-K09: 双向具象化 Refine/Abstract 算子 (Bidirectional Materializer)
- **输入参数**：`RefineToM4(RegionId, Count, ClassRevId)` / `AbstractToM1(RegionId)`。
- **升降级转换规格**：
  - Refine ($M1 \to M4$) 按模型保留查询、身份、关系、残留和已记录的随机选择形成细节候选，检查后切换权威表示。
  - Abstract ($M4 \to M1$) 先确认模型能保留声明的身份、资源、义务、历史和待办因果，再形成摘要及残留。视距、到期事件、关系和误差共同触发表示评估。
  - 启用质量守恒的模型按其量、单位、边界、源汇和误差检查转移，生成或消耗资源由相应世界规则记录。转换失败保留原表示。
- **LLD 映射**：[07_M1_ODE_DIFF_SOLVER_LLD.md](../03_layer_k_kernel_lld/07_M1_ODE_DIFF_SOLVER_LLD.md)。
- **验证场景**：`TC-AXIOM-03`。

#### FR-K10: WAL 预写日志与流式检查点 (WAL & DeltaBlock Persistence)
- **输入参数**：`AppendJournal(Transaction tx)` / `CreateCheckpoint()` / `RestoreSnapshot(RevisionId)`。
- **持久化规格**：采用 DeltaBlock 增量差分压缩算法持久化事务变更序列，支持纳秒级快照流式落盘与确定性历史回放。
- **LLD 映射**：`03_layer_k_kernel_lld/08_WAL_PERSISTENCE_REPLAY_ENGINE_LLD.md`。
- **验证场景**：`TC-K-07`。

---

### 3.2 Layer-N (Narrative & Cognitive Agent) 功能需求规格

#### FR-N01: 模态认知图谱系统 (Epistemic BeliefGraph)
- **数据结构**：主体认知图谱维护带权信念元组 $\langle Subject, Predicate, Value, Confidence, Source, Timestamp \rangle$。
- **演化规则**：所选心智模型声明衰减时间单位、证据融合、来源去重及纠错条件。参考指数衰减为 $Confidence(t) = C_0 \cdot \exp(-\lambda \cdot \Delta t)$。调查提供带范围和质量的观察，达到模型声明的纠错条件时修正信念，并保留支持或反对来源。
- **LLD 映射**：[01_EPISTEMIC_BELIEF_GRAPH_LLD.md](../04_layer_n_narrative_lld/01_EPISTEMIC_BELIEF_GRAPH_LLD.md)。
- **验证场景**：`TC-N-01`。

#### FR-N02: 时间指数衰减情境记忆库 (Episodic Memory Store)
- **检索算法**：基于加权评分公式：
  $$Score(ep) = Significance \cdot \frac{1}{1 + \lambda \cdot \Delta t} \cdot Relevance(\text{QueryContext})$$
  采用最小堆优先队列维护 Top-K 记忆切片，单次记忆检索耗时 $\le 0.5\text{ms}$。
- **LLD 映射**：`04_layer_n_narrative_lld/02_EPISODIC_MEMORY_STORE_LLD.md`。
- **验证场景**：`TC-N-02`。

#### FR-N03: 生理动机稳态状态机 (Homeostatic Drives FSM)
- **状态机规格**：持续跟踪饥饿（Hunger）、精力（Energy）、安全（Safety）、社交（Social）四维连续标量，在紧急阈值下触发状态跃迁，向 GOAP 规划器提交最高优先级目标。
- **LLD 映射**：`04_layer_n_narrative_lld/03_AGENT_DRIVES_HOMEOSTASIS_LLD.md`。
- **验证场景**：`TC-N-03`。

#### FR-N04: GOAP A* 动作空间规划器 (GOAP Action Planner)
- **搜索空间规格**：在状态空间图中以 $h(n) = \sum |S(k) - S_{goal}(k)|$ 为启发函数执行 A* 搜索，自动推导满足前置条件（Preconditions）并达成目标效应（Effects）的最优原子行动链。
- **LLD 映射**：`04_layer_n_narrative_lld/04_GOAP_ASTAR_ACTION_PLANNER_LLD.md`。
- **验证场景**：`TC-N-04`。

#### FR-N05: 最小充分叙事树 (MSNT Narrative Tree)
- **一致性约束**：按输出模式组织已采用状态、历史、角色知识、声称与未决情节。世界依赖可为图，MSNT 用于局部组织。作者提案、角色意图、叙事与世界补全分别按其契约检查，角色误解和谎言保留表达语义，新增世界事实通过明确的采用流程生效。
- **LLD 映射**：`04_layer_n_narrative_lld/05_MSNT_NARRATIVE_TREE_LLD.md`。
- **验证场景**：`TC-N-05`。

#### FR-N06: 自然语言类编译器 (Natural Language Class Compiler)
- **编译管线**：由创作 Agent 或生成提供者将目标转换为结构化候选，解析确切依赖，检查全部父类与 Trait 的类型、单位、范围及行为约束，形成规范化不可变定义。草稿引用定义后执行组合检查、预览和发布，实例创建及迁移分别采用。
- **LLD 映射**：`04_layer_n_narrative_lld/07_NATURAL_LANGUAGE_CLASS_COMPILER_LLD.md`。
- **验证场景**：`TC-N-06`。

---

### 3.3 Layer-D (Driver & Environment) 功能需求规格

#### FR-D01: DriverABI 抽象沙箱与上下文 (DriverABI Sandbox)
- **接口规范**：纯虚接口 `initialize()`, `step(DriverExecutionContext&)`, `shutdown()`。驱动仅能从执行上下文中读取只读切片快照，向输出缓冲区提交原子 `PatchSet`，严禁直接读写内核内存。
- **LLD 映射**：`05_layer_d_driver_lld/01_DRIVER_ABI_SANDBOX_CONTEXT_LLD.md`。
- **验证场景**：`TC-D-01`。

#### FR-D02: ServiceCapability 动态路由与热插拔 (Capability Routing)
- **路由拓扑**：基于服务能力标识与优先级拓扑路由驱动算法，支持在 60Hz 服务端主循环运行中在线热替换算法实现。
- **LLD 映射**：`05_layer_d_driver_lld/02_SERVICE_CAPABILITY_ROUTER_LLD.md`。
- **验证场景**：`TC-D-02`。

#### FR-D03: 双缓冲 2D 元胞微气候物理场 (Cellular Microclimate)
- **物理模拟规格**：$1024 \times 1024$ 网格，维持温度、湿度、燃料、高度四维连续场，支持顺风野火燃烧扩散方程与水文地势重力扩散差分计算，双缓冲原子交换零读写竞争。
- **LLD 映射**：`05_layer_d_driver_lld/03_CELLULAR_MICROCLIMATE_WILDFIRE_LLD.md`。
- **验证场景**：`TC-D-03`。

#### FR-D04: Minkowski 扫掠连续碰撞检测 (Minkowski Swept CCD)
- **碰撞算法**：将静态 AABB 障碍物进行包围半径 $r$ 的 Minkowski 和膨胀，计算运动射线与膨胀体的进入时间 $t_{enter}$，若 $0 \le t_{enter} \le 1.0$，精确返回碰撞时间点（TOI），彻底杜绝高速穿模。
- **LLD 映射**：`05_layer_d_driver_lld/05_MINKOWSKI_SWEPT_CCD_PHYSICS_LLD.md`。
- **验证场景**：`TC-D-04`。

#### FR-D05: NavMesh 动态 A* 寻路 (Dynamic NavMesh Pathfinder)
- **寻路规格**：分层导航网格，支持环境元胞起火或障碍物生成时局部节点动态阻断并触发实时重寻路（Re-pathing）。
- **LLD 映射**：`05_layer_d_driver_lld/06_NAVMESH_DYNAMIC_ASTAR_PATHFINDER_LLD.md`。
- **验证场景**：`TC-D-05`。

#### FR-D06: Reynolds Boids 群体协同模型 (Flocking System)
- **向量合成**：合成分离（Separation）、对齐（Alignment）、凝聚（Cohesion）三向物理向量，驱动大规模 NPC 群体自然协同运动。
- **LLD 映射**：`05_layer_d_driver_lld/07_BOIDS_FLOCKING_SPATIAL_GRID_LLD.md`。
- **验证场景**：`TC-D-06`。

---

### 3.4 Layer-S (Sensory) 功能需求规格

#### FR-S01: 视锥空间多边形几何裁剪 (Vision Frustum Geometry)
- **几何算法**：基于视场角（FOV）与极坐标方位角包络计算视锥多边形，剔除视锥范围外的所有空间实体。
- **LLD 映射**：`06_layer_s_sensory_lld/01_VISION_FRUSTUM_POLYGON_CLIPPING_LLD.md`。
- **验证场景**：`TC-S-01`。

#### FR-S02: 空间线段 BVH 视线遮挡剔除 (Raycast LOS Occlusion)
- **求交算法**：基于层次包围盒（BVH）树加速空间线段求交，精确判定观察者与目标之间的视线阻挡状态。
- **LLD 映射**：`06_layer_s_sensory_lld/02_RAYCAST_LOS_OCCLUSION_CULLING_LLD.md`。
- **验证场景**：`TC-S-02`。

#### FR-S03: 声学距离平方反比衰减 (Acoustic Decibel Decay)
- **物理方程**：严格执行 $L(d) = L_0 - 20\log_{10}(\max(1.0, d)) - \sum \text{Absorption}_{\text{obstacle}}$，低于 20.0 dB 阈值直接丢弃。
- **LLD 映射**：`06_layer_s_sensory_lld/03_ACOUSTIC_INVERSE_SQUARE_DECAY_LLD.md`。
- **验证场景**：`TC-S-03`。

#### FR-S04: 多模态感知刺激聚合流水线 (Multisensory Pipeline)
- **注入规格**：聚合视听复合物理刺激，计算带权置信度观测包（Observation），格式化为二进制 PDU 注入 Layer-N。
- **LLD 映射**：`06_layer_s_sensory_lld/04_MULTISENSORY_OBSERVATION_PIPELINE_LLD.md`。
- **验证场景**：`TC-S-04`。

---

### 3.5 Layer-X (External & Dedicated Server) 功能需求规格

#### FR-X01: 60Hz Dedicated Server 权威主循环 (Dedicated Server Loop)
- **时钟调度**：基于高精单调时钟以 60Hz 固定频率驱动主循环，严格控制单物理 Tick 执行时间 $\le 16.66\text{ms}$。
- **LLD 映射**：`07_layer_x_external_lld/01_TICK_LOOP_RATE_LIMITER_SCHEDULER_LLD.md`。
- **验证场景**：`TC-X-01`。

#### FR-X02: 空间兴趣管理 QuadTree 差分广播 (Interest Management)
- **空间裁剪**：维护空间四叉树（QuadTree），仅向活跃玩家视口半径（50m）内的客户端广播 DeltaBlock 状态增量。
- **LLD 映射**：`07_layer_x_external_lld/02_QUADTREE_AOI_VIEW_SUBSCRIPTION_LLD.md`。
- **验证场景**：`TC-X-02`。

#### FR-X03: 客户端预测 (CSP) 与权威重放对齐 (Client-Side Prediction)
- **对齐算法**：客户端维持环形输入缓冲区，收到服务端权威快照后比对历史状态，偏差超标时平滑回滚并重放未决输入。
- **LLD 映射**：`07_layer_x_external_lld/04_CLIENT_SIDE_PREDICTION_RECONCILIATION_LLD.md`。
- **验证场景**：`TC-X-03`。

#### FR-X04: Model Context Protocol (MCP) 服务端端点 (MCP Server)
- **服务接口**：按[MCP 主契约](../../docs/design/13-mcp-and-external-agent.md)提供能力发现、完整作者流程、扩展开发、模型任务、生成审核、角色观察与行动、保存恢复及操作结果查询。工具经 `tools/list` 和 `tools/call` 发现与调用，按所选协议版本适配 stdio 或 Streamable HTTP。
- **创作与扩展**：作者可从空草稿创建新世界。缺失模型由 Agent 在开发任务中实现、构建、测试和注册，再返回原草稿完成预览与采用。
- **权限与结果**：作者、开发者、模型提供者、审核者和角色分别鉴权。查询按对应视图过滤，角色提交行动意图，模型返回类型化结果。写入携带基线与业务键，分别报告处理、发布、审核、世界采用和持久化状态。
- **生成与演化**：支持创作、角色行为、叙事、补全，以及法则、模型、绑定与语义配置变化。按实际类别适用自动采用或人工确认，执行所需构建、验证、预览和迁移，并保存政策及实际结果。
- **LLD 映射**：`07_layer_x_external_lld/07_MCP_EXTERNAL_AGENT_BRIDGE_LLD.md`。
- **验证场景**：`TC-X-04`。

#### FR-X05: 空间分片与 2PC 跨服漫游协议 (2PC Entity Handoff)
- **一致性协议**：边界设置 20m 幽灵镜像带，跨服漫游执行两阶段提交（Prepare/Commit），杜绝实体丢失或双重存在。
- **LLD 映射**：`02_architecture_and_icd/08_DISTRIBUTED_SHARDING_TOPOLOGY_ICD.md`。
- **验证场景**：`TC-X-05`。

---

### 3.6 协议、Mod 与可观测性安全需求规格

#### FR-P01: Spec 26 二进制协议数据单元契约 (Binary PDU Contract)
- **帧头排布**：严格执行 20 字节定长 Packed 帧头：`[Magic 0x574C4D31 (4B)][Version: 1 (2B)][PduType (2B)][SeqId (4B)][PayloadLen (4B)][CRC32 (4B)]`，支持基于 `std::span` 的零拷贝反序列化。
- **LLD 映射**：`02_architecture_and_icd/02_SPEC26_BINARY_PDU_PROTOCOL_ICD.md`。
- **验证场景**：`TC-PROTO-01`。

#### FR-M01: SemVer 依赖图 Kahn 算法拓扑排序 (SemVer Kahn DAG)
- **算法规格**：解析 Mod 语义化版本依赖关系，构造有向依赖图并执行 Kahn 拓扑排序，检测并消除传递循环依赖。
- **LLD 映射**：`08_mod_and_wasm_lld/02_SEMVER_DEPENDENCY_GRAPH_RESOLVER_LLD.md`。
- **验证场景**：`TC-M-01`。

#### FR-M02: 分层虚拟文件系统 (Layered VFS)
- **挂载栈管理**：维护多层挂载栈，高优先级 Mod 动态覆盖底层静态资源，卸载时平滑回退至原版资产。
- **LLD 映射**：`08_mod_and_wasm_lld/03_LAYERED_VFS_RESOURCE_MOUNT_LLD.md`。
- **验证场景**：`TC-M-02`。

#### FR-M03: WASM 指令燃油配额沙箱 (WASM Fuel Sandbox)
- **沙箱安全**：基于指令计数的 WASM 沙箱，燃油耗尽触发即时中断，严格拦截内存越界与死循环挂起。
- **LLD 映射**：`08_mod_and_wasm_lld/01_WASM_SANDBOX_RUNTIME_ISOLATION_LLD.md`。
- **验证场景**：`TC-M-03`。

#### FR-O01: P50/P90/P99 延迟直方图无锁采样 (Telemetry Histograms)
- **监控架构**：基于无锁原子累加器统计单帧物理耗时与事务提交延迟分布。
- **LLD 映射**：`08_mod_and_wasm_lld/05_METRICS_TELEMETRY_RING_BUFFER_LLD.md`。
- **验证场景**：`TC-O-01`。

#### FR-O02: W3C / OpenTelemetry 分布式追踪 (TraceSpan Trees)
- **调用树追踪**：跨分片生成包含 TraceId 与 SpanId 的因果调用树，精准排障分布式事务延迟。
- **接口参考**：[TraceSpan 因果追踪](../../docs/api/observability.md)。
- **验证场景**：`TC-O-02`。

#### FR-O03: SHA-256 密码学防篡改审计日志链 (Cryptographic Audit Chain)
- **哈希链规格**：每个敏感操作在提交时链接前项哈希：$H_k = \text{SHA256}(Seq_k \parallel Timestamp_k \parallel Actor_k \parallel Action_k \parallel PayloadHash_k \parallel H_{k-1})$。
- **LLD 映射**：`08_mod_and_wasm_lld/06_CRYPTOGRAPHIC_AUDIT_LOG_CHAIN_LLD.md`。
- **验证场景**：`TC-O-03`。

---

## 4. 全量非功能性性能预算与硬件级物理配额矩阵 (NFR)

```
+---------------------------------------------------------------------------------------------------+
|                        WorldLoom 60Hz 权威服务端单物理帧时间预算分配表 (16.666ms Total)            |
+---------------------------------------------------------------------------------------------------+
| 1. Layer-K 事务冲突比对、三层状态直和推导与原子提交:             2.500 ms ( 15.00% )               |
| 2. Layer-D 物理运动、Minkowski CCD 碰撞检测与 NavMesh A* 寻路:   5.500 ms ( 33.00% )               |
| 3. Layer-D 2D 双缓冲元胞微气候与水文流体扩散迭代:                2.000 ms ( 12.00% )               |
| 4. Layer-S 视锥空间多边形裁剪、BVH 射线求交遮挡与声学衰减:       3.000 ms ( 18.00% )               |
| 5. Layer-N 主体信念图谱更新、记忆衰减检索与 GOAP 动作规划:       2.000 ms ( 12.00% )               |
| 6. Layer-X 空间兴趣管理 QuadTree 视距裁剪与 DeltaBlock 二进制封包: 1.000 ms (  6.00% )             |
| 7. 硬件中断与系统调度安全冗余余量 (Safety Margin):              0.666 ms (  4.00% )               |
+---------------------------------------------------------------------------------------------------+
```

| 需求编号 | 指标维度 | 严格量化预算与门禁阈值 | 测量环境与测试方法 |
|---|---|---|---|
| **NFR-TIME-01** | 服务端单帧时间 | 60Hz 权威服务端单物理帧严格锁定 $\le \mathbf{16.66ms}$（P99 延迟 $< \mathbf{12.0ms}$）。 | 真实独立服务端 60Hz 物理循环基准压测。 |
| **NFR-TIME-02** | 宏观世界调度耗时 | M1 权威常微分方程组步进（0.1Hz）单次执行时间严格 $\le \mathbf{2.0ms}$。 | 调度器多频分频耗时高精时钟采样。 |
| **NFR-MEM-01** | 单节点总常驻内存 | 单服务器节点常驻物理内存上限严格限制在 $\le \mathbf{256.0MB}$。 | AddressSanitizer / Valgrind 原生内存检测。 |
| **NFR-MEM-02** | 单实体内存配额 | 全量离散实体（M0~M4）索引元数据 $\le \mathbf{64B}$/实体；活跃 M4 物理实体全量组件 $\le \mathbf{512B}$/实体。 | 结构体内存排布 `static_assert` 编译期断言。 |
| **NFR-CAP-01** | 全量实体承载容量 | 单节点支持 $\ge \mathbf{100,000}$ 个离散实体索引，视口活跃物理实体支持 $\ge \mathbf{2,000}$ 个。 | 10 万真实实体全量并发内存压测。 |
| **NFR-NET-01** | 客户端下行带宽 | 单客户端 60Hz 差分同步下行带宽严格控制在 $\le \mathbf{128KB/s}$。 | 真实网络套接字数据流嗅探统计。 |
| **NFR-NET-02** | 协议打包额外开销 | 跨层二进制定长 PDU 头部开销占总网络传输比例严格 $\le \mathbf{5\%}$。 | 二进制 PDU 吞吐与有效载荷比率基准。 |
| **NFR-SEC-01** | 协议篡改拦截率 | 跨层二进制数据包单比特变异篡改拦截率达到严格的 $\mathbf{100\%}$（CRC32 校验域）。 | 100 万次变异模糊测试 (Mutation Fuzzing)。 |
| **NFR-GC-01** | 垃圾回收停顿时间 | 核心系统层（K, D, S, X）采用 C++20 原生编译，**GC 停顿时间恒等于 0ms**。 | 真实调度延迟抖动硬件级分析。 |

---

## 5. 验收任务

| 用例组 | 输入与检查 |
|---|---|
| TC-AXIOM-01 至 TC-AXIOM-07 | 在原生数据结构上检查有限状态封闭性、正交变换、C3 MRO、启用的质量规则与因果顺序 |
| TC-PROTO-01 至 TC-PROTO-05 | 编解码字节流，检查 IEEE CRC32、长度、单比特损坏及指定的百万次变异输入 |
| TC-INTEG-01 至 TC-INTEG-05 | 在 60Hz 服务循环中运行二维世界，检查行动、状态、观察、资源与保存恢复 |
| TC-BENCH-01 至 TC-BENCH-05 | 固定 100,000 实体负载，测量吞吐和 P99 延迟，比较 10,000 TPS 及 12ms 预算 |
