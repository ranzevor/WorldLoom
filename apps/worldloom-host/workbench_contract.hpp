#pragma once

#include "../worldloom-runtime/agent_protocol.hpp"
#include "../worldloom-runtime/model_contract.hpp"
#include <algorithm>
#include <string_view>

namespace worldloom::apps::workbench_contract {

using namespace agent_protocol;

struct Contract {
    std::string_view name;
    std::string_view grant;
    const char* description;
    std::string_view fields;
};

inline constexpr Contract contracts[]{
    {"list_capabilities","capability:list","按 categories、状态和精确版本查看模型、对象类型、提供者和世界能力。combination.value 交付端口、依赖、来源和调用方式。实例目录按当前观察范围裁剪。","categories capability_id version content_id availability ports include_model limit cursor"},
    {"check_compatibility","capability:list","用 reference 和 category 选择目录内容，按 requirements 比较端口、依赖、参数、来源作品及目标。指定 model 时读取已登记执行制品的隔离与依赖。","capability_id! reference category model requirements require_process_fault_isolation require_controlled_memory"},
    {"create_task","task:manage","创建任务，可用 program 声明按序执行的工具。步骤含 id、tool、arguments 和可选 select 结果名到路径的映射。arguments 值可用 $step 和可选 path 引用已完成的步骤，添加 as 为 number 可将十进制文本转成数值，列表序号从 1 开始。when 按前序步骤决定是否执行，accept 按本步原始结果判定是否满足目标。只读步骤可用 wait 等待下一次读取。查询实例、对象或评价目标时，window 可累计 2 至 1024 次不同修订的实际读数，spacing 指世界时间最小间隔，max_gap 用于超时重新取样。on_unmet 为 continue 时可按结果中的 window.satisfied 决定后续步骤。window.collect 按 args 和 expected 的路径采集标量，可用 lag 指定结果滞后读数，window.observations 可直接交给模型推导。approval 设为 author 时先审阅代入后的参数，review 设为 author 时审阅执行结果。发布、登记定义、建立实例或分支、应用合并会先等待作者审阅输入。repeat 从 from 指定步骤起重复，最多 max_rounds 轮，trigger 可选 manual、immediate 或 world_change。until 使用 when 判据读本轮保留的结果，carry 每项含 step、path 和 initial。convergence.terms 用传值名称指定 absolute 和可选 relative，前后两轮的差不超过绝对误差加相对误差乘两次读数中最大的绝对值时计入连续达标次数，consecutive 指定需要几轮，默认一轮。有 until 时两项都要满足。用 $step 为 @round、path 为 [number] 或 [values,名称] 的引用读取轮号或传值。completion.criteria 按最终步骤结果评价整项任务，outputs 按名称指定 step 与 path，tools 限定工具，max_calls 限定总分派次数。","title! intent plan_steps program repeat completion budget_ref world_ref"},
    {"list_tasks","operation:read","按当前范围、任务状态和游标列出可读取的任务。可用于行动的联合求值会给出 evaluation_boundary 和各项 readings。","status limit cursor"},
    {"get_task","operation:read","读取计划、修订和任务状态。可指定 output 单独读取已完成任务的一份交付物，并用 completion_id 与 expected_plan_revision 锁定约定和修订。","task task_id output completion_id expected_plan_revision"},
    {"revise_task_plan","task:manage","按预期修订调整目标和操作计划。","task task_id expected_plan_revision plan_steps program repeat completion intent"},
    {"control_task","task:manage","开始、暂停、继续或取消任务。nominate 按 assignee 邀请任务执行人，候选人用 accept_handoff 或 decline_handoff 决定。withdraw_handoff 撤回邀请，recall_task 由发起人收回已交出的任务。按 expected_plan_revision 处理。作者按 candidate_id 执行 approve 或 reject，退回需要 note。开始或继续时可选 background，立即返回 execution_operation，随后通过 get_task 读取进度。continue_on_result 允许计算结果、实例变化或协作回复唤起等待步骤。worldloom_authoring_agent 的 read_brief、offer_receipt 可用 wait 和 accept 分别等待 brief_id、offer_id 对应的变化。用 receipt.delivery.state 区分试运行、应用、撤销和放弃。取消任务时 interrupt_actions 可请求中止该任务发起的持续行动，默认为继续。查看 action_requests 的实际阶段和回执，尚未处理的行动可再次请求中止。query_world、query_entity、evaluate_objective、get_world_runtime 和 get_action_result 使用 wait 与 accept 监听当前实例。沿用剩余步数和原执行范围。max_steps 默认 32，重复计划可指定至多 4096。","task task_id expected_plan_revision command! max_steps candidate_id note background continue_on_result interrupt_actions assignee"},
    {"register_objective","task:manage","在世界及其分支登记不可变的目标版本。conditions 由 metric、op 和 value 组成。量度可选择对象属性、存在、世界时间、修订、关系数量或属性的汇总。where 对汇总对象做属性筛选。","objective_id! version! title! conditions! mode view"},
    {"propose_objective","task:manage","按登记引用提出目标版本。首次采用传 initialize，更新传 expected_active。系统比较目标标题与判据，分别应用 objective_title 与 objective_standard 策略，同一次决定切换完整版本。有采用权限且策略全为自动时可指定 apply_if_automatic。","objective! initialize expected_active apply_if_automatic"},
    {"get_objective","world:query","使用完整的 objective 引用，或用 active_id 读取当前采用的目标。","objective active_id"},
    {"list_objectives","world:query","分页列出当前范围内的目标版本和观察视角。","objective_id limit cursor"},
    {"evaluate_objective","world:query","在同一份可见状态上评估指定版本的 objective、当前采用的 active_id 或临时 conditions。作者视角可按 interval 的 start 至 end（不含）评价已提交的变化。可选 start_revision 限定起点修订，mode 选 all 或 any。结果不完整时读取 incomplete_reason 和已覆盖的 points。field 使用 entity_id 和 field_id。relations 按 type_id、from、to 或 label 筛选。count、min、max、sum、mean、all、any 可用 entities 与 where 筛选。","world conditions view mode objective active_id expected_revision interval"},
    {"list_resource_budgets","budget:read","列出当前作用范围可读取的预算、来源和可用额。","cursor limit"},
    {"close_resource_budget","budget:manage","在没有未结算预留及未关闭下级预算时释放子预算。","budget budget_id confirm!"},
    {"create_resource_budget","budget:manage","创建资源预算，可从父预算划拨。","budget_id! limit! unit parent_budget_id derivation_mode"},
    {"get_resource_budget","budget:read","读取预算及其已占用、已消费和可用额度，分页返回预留及计量回执。","budget budget_id limit cursor"},
    {"revise_resource_budget","budget:manage","调整资源上限和未发送请求的保留策略。","budget budget_id expected_limit! new_limit! authorize_cancel_unsent"},
    {"query_world","world:query","按世界修订和观察视角读取 status、fields、entities、relations、aggregate、events、event、causes、cognition、sample、rules 或 definition。neighbors 用 entity_id、space 读取可见的空间邻居，按距离与身份排序。space 与模型的空间邻域使用同一参数，aggregate 可用相同参数统计邻居。group 将 items 中的 id 和 query 固定在同一可见修订。单项用返回的 query 和 next_cursor 继续读取。route 从 from 到 to 查询可见关系的最低成本路径，可指定 direction、depth、max_cost 和 exclude。label 限定一种关系，costs 按关系名列出允许的关系和成本。timing 选择 earliest 时，按通行时长和等待合计寻找最早到达路径，可设 depart_after 延迟出发。世界包的 fields 返回可查询的 model_queries。作者用 model 在 query 传入其中一项，并用 entity_id 指定主体，默认读取世界主体。作者通过 resolution 读取逐对象更新频率、匹配数量、当前档位和群体展开的在场人数、保留人数、可恢复身份与资源库存，使用 entity_id 或 population 指定对象或演化项。作者使用 agents 读取自主角色最近一轮的候选数、职责判断、选定行动和执行修订。世界包按 actor_id 或游标读取居民行为、当前目标、行动和状态。entities 和 aggregate 的 filter 可筛选 name、category、generated、objects、fields、where、adjacent。aggregate 使用 measures 中的 id、op 和 field_id 统计 count、present、true_count、sum、mean、min、max 或 deviation。可按 group_by 指定 category 或属性编号。relations 可选 entity_id、direction、other_id、label、type_id 和 stage。默认只读有效关系，作者可选择预约、已结束或全部阶段。分页默认 pinned，实体与关系也可用 consistency 为 live 从上次编号继续。checkpoints 列出可见存档。checkpoint_id 或 at_time 选择历史边界，compare 用 from_checkpoint 指定对比起点。transitions 使用 entity_id、before 和 after 属性编号数组及可选 rule_id，沿连续历史回读同一对象的变化。rows 可作为创作状态表，origins 给出每行的出处，coverage 标出重复、歧义及读取边界。events 可按 entity_id、field_id、rule_id 以及 participant_role、directive_id、decision_source 筛选。event.participation 记录决定来源、职责、参与会签的角色和行动参数。missing 标明需重新给出的文字和新生对象。rehearsal 由 decisions 中的 revision、action_id 及可选 supply 组装角色回放。按 missing 中的键提供文字或目标名称，数字类型的 target 表示编号。ready 后可把 sequence 加入创作任务，或将 role_id 和 trial_inputs 传给 compose.rehearse。events 和 event 也可按实际执行的 model_id、artifact_id 或 model_role 查找计算。primary 为主模型，select 为按条件选用，compare 为对照，require 为裁定，disagree 为对照差异超出容差，task 为世界行动实际使用的模型任务交付物，event.evaluations 记录参数、来源端口和模型版本。event 使用 revision，可按 entity_id、field_id 筛选。causes 按 revision、entity_id 和 field_id 追溯实际计算输入与变化来源，可选 depth 和 limit。sample 传 query.layer，点读用 u、v，路线用 path、samples，区域统计用 area。网格用 region 指定 left、top、right、bottom、columns、rows，逐行含边界，球面经度和环面可跨接缝，点数不超过图层的 max_pixels。","world! query! view!"},
    {"query_entity","world:query","通过 entity_id 读取对象属性，可按 fields 筛选。revision、at_time 或 checkpoint_id 可选择明确的实例边界。","world entity_id! view revision at_time checkpoint_id fields"},
    {"create_world_draft","draft:create","将独立预览的定义保存为作品初始修订。使用项目范围和业务编号。","proposal! preview_id! steps intent"},
    {"get_world_draft","draft:read","读取指定草稿或指定修订。","draft! revision"},
    {"edit_world_draft","draft:edit","在指定修订上保存完整的预览提案，其他修订保持原状。","draft! proposal! preview_id! steps intent"},
    {"create_draft_branch","draft:create","从作品草稿建立独立创作分支。","base_draft! expected_revision! new_branch_id!"},
    {"merge_world_draft","draft:edit","plan 比较指定分支和目标修订，按 resolutions 中的路径选择 target 或 source。作者用 apply、plan_id 和 confirm 确认预览的合并结果。","op! target_draft! branch_draft! resolutions steps plan_id confirm"},
    {"compile_definition","definition:compile","在指定能力目录上编译草稿定义。","draft catalog body"},
    {"register_definition","definition:register","登记编译候选并更新能力目录。","candidate! catalog!"},
    {"get_definition","definition:read","读取固定版本的定义。","definition!"},
    {"list_classes","definition:read","列出可复用的对象类型及精确版本。","class_id cursor limit"},
    {"get_class_revision","definition:read","读取类型的父类、特征、解析顺序和实际生效的属性。","reference!"},
    {"create_class_revision","definition:register","声明对象类型的属性、父类与特征。父类排在特征之前。选定的版本可用于创作 Agent 对象表。","class_name! class_id! version! fields! parents inherit_defaults"},
    {"validate_world_draft","draft:validate","依据语义、目录版本和执行配置检查作品。","draft! catalog semantics execution_profile"},
    {"preview_world","world:preview","在指定草稿与验证版本上重放输入和查询。","draft! validation recipe inputs queries execution_profile"},
    {"publish_world","world:publish","将明确的草稿、依赖和预览版本固定为发行版。","draft! validation preview dependencies"},
    {"create_world","world:create","按发行版及开局建立运行实例。","release! initial execution_profile"},
    {"create_world_branch","world:create","从指定分支或存档建立独立世界实例。","source_branch new_branch_id! world checkpoint"},
    {"plan_branch_adoption","world:query","计算来源分支到目标分支的采用计划。","target_branch source_branch"},
    {"apply_branch_adoption","world:action","只采用来源分支的明确创作编辑。","target_branch source_branch! plan_id! confirm!"},
    {"plan_history_change","world:query","在指定存档上重放行动并规划独立历史分支。","checkpoint_id! new_branch_id! actions!"},
    {"apply_history_change","world:action","确认存档、来源定义及行动后建立独立历史分支。","checkpoint_id! new_branch_id! actions! change_id! confirm!"},
    {"get_history_change","world:query","查询历史变更的状态与重算结果。","change_id"},
    {"get_world_runtime","runtime:read","返回世界实例的修订、时钟和执行状态。","world instance_id"},
    {"set_world_execution","runtime:manage","设置运行、暂停、卸载或归档。卸载和归档需确认，在线时可明确选择断开。","world instance_id stage! expected_stage confirm disconnect"},
    {"request_world_advancement","runtime:advance","按世界法则推进，遇到 until、指定目标 objective、取消或步数上限停止。用 active_id 在接受操作时锁定当前目标版本。budget_ref 按实际推进步数结算。observation 可按 view、query 原子读取结束边界；应用调用受绑定的 observation_policy 限制。","world target_time! app_binding_id until objective active_id budget_ref max_steps observation"},
    {"list_application_bindings","binding:read","列出实例上的应用、用途、权限和要求。","cursor limit"},
    {"list_subscriptions","world:query","列出调用者在当前实例的订阅与各通道游标。","cursor limit"},
    {"reveal_subscription","policy:admin","在原始事件之后发布作者选择公开的说明，保留来源位置。","position! visible_summary! confirm!"},
    {"create_application_binding","binding:manage","绑定应用、实例和可触发操作。模型依赖可按标识、version、content_id 与 contract 的输入输出范围约束新定义。observation_policy 指定推进后可读的 queries、view、max_steps 和可选 budget_ref。","binding_id! app_id! instance_id! app_config_version! purpose requirements can_trigger_advance can_trigger_completion observation_policy"},
    {"get_application_binding","binding:read","查询应用对世界的绑定。","binding_id!"},
    {"close_application_binding","binding:manage","结束一项应用绑定。","binding_id!"},
    {"create_subscription","subscription:manage","为应用绑定创建可见视角的事件订阅。","subscription_id! branch_id app_binding_id view_version! mode from_position can_read_hidden_author_reason allow_out_of_order_ack"},
    {"read_subscription","world:query","分页读取事件与状态，遇到缺口可用 rebase 重新对齐。","subscription_id! from_position limit view_version state_cursor rebase"},
    {"ack_subscription","subscription:manage","确认事件位置、通道和状态修订。","cursor_id subscription_id ack_position! ack_stage! media_channel network_seq state_revision view_version cumulative segment complete restart"},
    {"close_subscription","subscription:manage","结束事件投递订阅。","subscription_id!"},
    {"plan_control_change","control:manage","为实例对象规划控制绑定。exclusive 由指定身份执行，collaborative 由 proposer_id 提议并由指定身份决定，priority 按 priority_order 选出已提交的最高优先级意图。in_flight 指定等待或移交正在执行的行动。","actor_id! new_controller_id new_binding_id mode proposer_id priority_order rule_ids until release in_flight"},
    {"apply_control_change","control:manage","按计划身份和原绑定采用控制交接，明确作用范围和在途处置。","actor_id! new_controller_id expected_binding_id! new_binding_id mode proposer_id priority_order rule_ids until plan_id! release in_flight"},
    {"list_control_bindings","world:query","列出本人参与或受托管理的对象控制绑定和修订。","limit cursor"},
    {"get_control_binding","world:query","读取对象的控制修订、生效范围和当前身份可执行的操作。","actor_id!"},
    {"list_control_intents","world:query","在当前实例边界读取本人提出或有权裁定的行动意图。","actor_id!"},
    {"propose_control_intent","world:action","向当前绑定提交一项行动意图或取消正在进行的行动。依次按控制修订和世界修订核对。","actor_id! binding_id! binding_revision! world_revision! action!"},
    {"decide_control_intent","world:action","执行或拒绝对应的待裁定意图。提议人可在裁定前撤回。","actor_id! binding_id! binding_revision! world_revision! intent_id! decision!"},
    {"get_connection_endpoints","world:query","读取本实例可绑定的行动、行动者和目标。可用 search 筛选对象。","search cursor limit"},
    {"list_world_connections","world:query","查看具有访问权的跨世界连接、当前版本和可用状态。","cursor limit"},
    {"list_external_connections","world:query","查看可使用的外部连接和可执行操作。","cursor limit"},
    {"list_connection_operations","operation:read","按连接读取本身份可见的请求和世界回执。kind 可为 inbound、outbound、exchange。","connection_id! kind status cursor limit"},
    {"set_world_connection","connection:manage","按连接修订暂停或恢复跨世界交换。","connection_id! expected_revision! enabled!"},
    {"set_external_connection","external:manage","暂停或恢复外部连接。暂停后仍可处理已提交的请求。","connection_id! expected_revision! enabled!"},
    {"plan_world_connection","connection:manage","指定两端世界、分支和行动。在 parameters 内使用仅含 $input 的对象引用输入键，空键引用整个输入，列表用键名和从 1 开始的序号逐级取值。","connection_id! source_world! target_world! source_branch! target_branch! source_action! target_action! input_schema"},
    {"apply_world_connection","connection:manage","为明确的两条分支建立连接。","plan_id! connection_id! source_world! target_world! source_branch! target_branch! source_action! target_action! input_schema"},
    {"get_world_connection","world:query","读取世界连接。","connection_id!"},
    {"submit_connection_operation","world:action","使用唯一业务身份提交跨世界操作。","connection_id! unique_identity! input!"},
    {"plan_external_connection","external:manage","规划外部系统连接。","connection_id! target_system! provider_id! operations input_action expected_unit unit_divisor input_schema operation_contracts"},
    {"apply_external_connection","external:manage","建立外部连接并声明单位换算。","plan_id! connection_id! target_system! provider_id! operations input_action expected_unit unit_divisor input_schema operation_contracts"},
    {"get_external_connection","world:query","读取外部连接配置。","connection_id!"},
    {"submit_external_input","external:input","提交带来源、单位、修订和时刻的外部输入。","connection_id! record_id! raw_value! raw_unit revision! occurred_tick! received_tick!"},
    {"submit_external_operation","external:execute","submit 创建待处理请求。提供者通过 complete 或 reject 提交实际结果，发起人可 withdraw 撤回。","connection_id! op! operation input operation_id result"},
    {"get_external_operation","operation:read","按操作编号读取状态，省略编号列出可处理的请求。","connection_id! operation_id"},
    {"plan_world_migration","world:migrate","在隔离试运行中计算目标发行版的明确编辑。","world! target_release!"},
    {"apply_world_migration","world:migrate","作者按 plan_id 确认发行版的编辑，保留世界进度。","world! target_release! plan_id! confirm!"},
    {"list_provider_contracts","capability:list","发现可领取或申请的提供者契约、版本及数据格式。","capability_id task_category limit cursor"},
    {"register_provider_contract","model:register","登记数据提供者契约。providers 是允许领取任务的主体标识列表。","capability_id! version! task_category! description! input_schema! output_schema! providers!"},
    {"set_provider_contract","model:register","由登记人在原作用范围停用或启用契约。停用会收回现有租约。","model! expected_revision! enabled!"},
    {"review_model_result","model_task:request","申请人按候选标识接收、退回修改或拒绝。退回时说明原因。","model_task! candidate_id! decision! note"},
    {"list_extensions","extension:develop","列出当前范围可见的扩展任务与构建状态。","capability_id status limit cursor"},
    {"get_extension","extension:develop","读取一项扩展的接口、源码、依赖和编译诊断。","extension_task!"},
    {"list_model_tasks","model_task:request","按提供者身份和作品范围列出可领取或本人参与的计算任务，不包含租约凭证。","capability_id status limit cursor"},
    {"get_model_task","model_task:request","申请人或认领者读取计算任务的端口数据与结果。","model_task!"},
    {"reassign_model_task","model_task:request","任务申请人在结果提交前按当前修订改派。provider 指定下一位获准提供者，或用 open=true 重新开放领取。旧租约随改派结束，任务输入、模型和边界不变。","model_task! expected_revision! provider open"},
    {"update_model_lease","model_task:claim","按原租约续租或归还。续租时指定 lease_seconds 并使用新回执。","model_task! command! lease_token! lease_seconds"},
    {"cancel_model_task","model_task:request","由任务申请人取消未完成的计算请求。","model_task!"},
    {"create_extension","extension:develop","声明扩展级别、能力标识、版本和目标环境。worldloom_scalar 使用 portable、入口 value 和 0 至 16 个输入。整数模型使用 wasm_c_subset、native_cxx 或 worker_cxx。","capability_id! model_version! extension_level! entry! inputs! target_platform! abi_version! toolchain! description parent_task target_draft"},
    {"update_extension","extension:develop","更新扩展源码。worldloom_scalar 的 source_code 为 JSON 字符串，包含 profile 与对应的 expression、conversion、response、distribution 或 nodes 和 output，可附上 contract。每个依赖用 role 的 input:参数名 和 reference 指定上游产物。未连接的同名参数共享输入。","extension_task! source_code dependencies description"},
    {"build_extension","extension:build","从源码构建并固定产物身份。expected_source 可锁定源码、依赖与接口对应的 implementation_id。","extension_task! expected_source"},
    {"test_extension","extension:test","按声明的输入和期望执行指定制品的扩展契约。","extension_task! tests! expected_artifact"},
    {"register_model","model:register","登记经过构建的能力版本与执行绑定。","extension_task! artifact! capability_id! execution_binding"},
    {"request_model_task","model_task:request","按世界或草稿修订申请任务。model 选择登记的计算模型或提供者契约，input 按对应模式填写。execution 可设 leased 供 provider 认领或 host 在宿主执行登记制品。readings 用 view 选择 author 或 actor。world 可选固定的 world、world_draft 或 compose.opening 返回的 world_definition，后两种只读作者的开局。ports 按端口指定 entity_id 与 field_id、time 或 revision，input 仅提供其余常量。reuse 允许确定性制品复用本人在同一范围、版本、边界和输入下的结果。budget_ref 每次求值或符合契约的交付消耗一单位。","input! capability_id! model! world! provider task_category read_view readings execution reuse budget_ref"},
    {"claim_model_task","model_task:claim","按提供者能力与租期认领计算。","model_task! provider_capability! lease_seconds!"},
    {"submit_model_result","model_task:submit","按租约、版本和输入边界提交 TypedValue。计算模型可提交对应类型的标量或指定 evaluate 为真执行任务锁定的登记制品，提供者契约交付对应格式的候选。","model_task! expected_model! lease_token! result evaluate"},
    {"list_change_candidates","policy:read","按当前项目、世界或实例读取候选及策略修订。","status cursor limit"},
    {"get_change_candidate","policy:read","读取候选的原值、拟采用值、审阅决定与实际采用状态。","candidate candidate_id expected_candidate_revision"},
    {"propose_adoption_policy","policy:admin","提交当前范围的策略候选。policy_change 管理策略修订，creator_proposal 管理创作提议，model_result 管理提供者结果。objective_title 和 objective_standard 只分别管理目标名称与判据。","category! mode! expected_policy_revision! required_approvals allow_model_proposal single_budget_limit auto_adopt_max_budget max_allowed_budget require_current_role allow_revocation inherits_from"},
    {"resolve_adoption_policy","policy:read","解析当前范围与类别的有效策略和来源。","category!"},
    {"confirm_adoption_policy","policy:admin","按内容标识确认工作台的第一条策略变更规则，返回绑定此次修订的确认引用。","candidate candidate_id expected_candidate_revision! content_id! confirm!"},
    {"initialize_adoption_policy","policy:admin","按原始作者确认引用建立首项策略。","candidate candidate_id confirmation! expected_candidate_revision!"},
    {"review_change","policy:review","按预期修订明确批准或退回所选变更项。","candidate candidate_id part_ids! approved! expected_candidate_revision! expires_at"},
    {"revoke_change_review","policy:revoke_review","撤回自己的审阅决定。已应用的内容不会被回退。","decision decision_id"},
    {"adopt_change","policy:adopt","按候选和策略的准确修订作出采用决定。提议和提供者结果仍需作者或请求方接手。","candidate candidate_id expected_candidate_revision! expected_policy_revision! confirm!"},
    {"submit_action","world:action","向授权世界实例提交行动。parameters 可按名称提供输入对象，单个整数输入可用整数字符串。from_task 可指定 task、expected_plan_revision、completion_id 和 ports 映射，将同一世界修订中联合求值的交付物按名称用作行动参数。其余 parameters 按名提供。","world! rule_id! actor_entity! target_entity parameters from_task long_action request_id"},
    {"advance_action","world:action","按世界修订、行动编号和行动者推进长行动。定时行动只可主动取消，到期由时钟结算。","world! rule_id! actor_entity! action_id! command! request_id"},
    {"get_action_result","operation:read","在提交时的实例和分支中读取行动的当前阶段与回执。","lookup! view"},
    {"create_checkpoint","world:checkpoint","为目标世界建立存档边界。","world! destination! storage_profile!"},
    {"restore_checkpoint","world:restore","将指定存档恢复到明确目标。","checkpoint! target! execution_profile! storage_profile!"},
    {"plan_data_retention","retention:manage","按真实存档版本规划压缩归档与在线空间释放，保留历史查询、重放和创建分支能力。","checkpoint_id!"},
    {"apply_data_retention","retention:manage","确认选择的归档计划。存档仍可按原身份读取。","checkpoint_id! plan_id! expected_storage_revision! confirm!"},
    {"get_data_retention","operation:read","读取保留操作结果。","retention_id"},
    {"list_operations","operation:read","按当前身份、作用范围、工具和状态分页读取实际操作。","tool status limit cursor"},
    {"recover_operation","operation:recover","补全实例创建已采用、但未完成的持久存储，保留原操作与回执。","operation! expected_revision!"},
    {"get_operation","operation:read","按操作引用或当前身份和作用范围中的工具名与业务键读取已授权的操作结果。","lookup!"},
    {"explain_operation","operation:read","读取操作决定、执行边界、失败原因、实际存储状态和子操作。按 lookup 或 operation 定位。","lookup operation view limit depth"}
};

inline const Contract* Find(std::string_view name) {
    if (!name.starts_with("worldloom_")) return nullptr;
    name.remove_prefix(10);
    const auto it=std::find_if(std::begin(contracts),std::end(contracts),[&](const auto& entry){return name==entry.name;});
    return it==std::end(contracts) ? nullptr : it;
}

inline Value Output(const Contract& entry) {
    const auto ref=[](const char* key) {
        return Value(Value::Object{{"$ref",Value(std::string("#/$defs/")+key)}});
    };
    const auto list=[](Value schema) {return Value(Value::Object{{"type",Value("array")},{"items",std::move(schema)}});};
    const auto fields=[](Value::Object properties) {
        return Value(Value::Object{{"type",Value("object")},{"properties",Value(std::move(properties))}});
    };
    const auto any=Value(Value::Object{});
    const auto text=Type("string"),flag=Type("boolean"),object=Type("object"),array=Type("array");
    const auto number=Value(Value::Object{{"type",Value(Value::Array{Value("integer"),Value("string")})}});
    const auto resource=ref("resource"),version=ref("version"),snapshot=ref("snapshot"),typed=ref("typed");
    const auto cursor=std::pair<std::string,Value>{"next_cursor",text};
    const auto name=entry.name;
    Value data=any;
    if (name=="list_capabilities") {
        const auto item=fields({{"reference",version},{"input_schema",version},{"output_schema",version},{"error_schema",version},
            {"state_schema",version},{"availability",text},{"execution",typed},{"combination",typed},{"retention",typed},
            {"validation",typed},{"dependencies",list(ref("dependency"))},{"compatible_profiles",list(version)}});
        data=fields({{"catalog",snapshot},{"entries",list(item)},{"complete",flag},cursor});
    } else if (name=="check_compatibility") {
        data=fields({{"capability_id",text},{"reference",version},{"category",text},{"compatible",flag},{"inputs",array},
            {"availability",text},{"dependencies",array},{"missing_guarantees",list(text)},{"findings",array},{"stage",text},
            {"base_id",text},{"bindings",array},{"execution_order",array},{"model_versions",array}});
    } else if (name=="query_world") {
        data=fields({{"boundary",snapshot},{"semantics",version},{"view",typed},{"world_time",typed},
            {"answer",typed},{"coverage",typed},cursor});
    } else if (name=="query_entity") {
        data=fields({{"world",resource},{"entity_id",number},{"revision",number},{"world_time",number},
            {"view",text},{"name",text},{"category",text},{"source",text},{"generated",flag},{"birth_id",text},{"retired",flag},{"fields",object}});
    } else if (name=="evaluate_objective") {
        data=fields({{"objective",version},{"active_id",text},{"activation",resource},{"criteria_id",text},{"world",resource},{"view",text},{"mode",text},
            {"matched",number},{"satisfied",flag},{"complete",flag},{"conditions",array},{"revision",number},{"evaluated_time",number},
            {"interval",object},{"points",list(object)},{"incomplete_reason",text}});
    } else if (name=="register_objective" || name=="get_objective" || name=="list_objectives") {
        auto objective=fields({{"objective",version},{"title",text},{"author",ref("principal")},{"created_at",text},
            {"active",flag},{"active_objective",version},{"activation",resource},{"condition_count",number},{"mode",text},{"view",text},{"scope",object},{"criteria",object}});
        data=name=="list_objectives"?fields({{"items",list(objective)},{"complete",flag},cursor}):objective;
    } else if (name=="create_checkpoint" || name=="restore_checkpoint") {
        data=fields({{"target",snapshot},{"boundary",snapshot},{"checkpoint",version},{"execution_profile",version},
            {"storage_profile",version},{"persistence",array}});
    } else if (name=="list_tasks" || name=="control_task" || name=="get_task" || name=="create_task" || name=="revise_task_plan") {
        const auto wait=fields({{"instance",resource},{"model_task",resource},{"collaboration",resource},
            {"remaining",number},{"next_round",flag},{"context",object}});
        auto task=fields({{"task_ref",resource},{"creator",ref("principal")},{"title",text},{"intent",text},
            {"plan_id",text},{"offer",OfferRecord()},
            {"executor",ref("principal")},{"nominee",ref("principal")},{"assigned_to",ref("principal")},{"initiator",flag},
            {"assignees",list(ref("principal"))},{"invited",flag},{"transferable",flag},{"handoffs",list(object)},{"action_requests",list(object)},{"interrupt_pending",flag},
            {"state",text},{"plan_revision",number},{"plan_steps",list(text)},{"program",list(object)},{"results",list(object)},
            {"candidate_id",text},{"pending_result",object},{"reviews",list(object)},{"evaluation",object},{"problem",text},
            {"completion",object},{"completion_id",text},{"dispatched",number},{"changes",list(object)},{"source",object},{"evaluation_boundary",snapshot},{"readings",object},{"outputs",list(text)},{"output",text},{"value",any},
            {"repeat",object},{"round_input",object},{"rounds",list(object)},{"outcome",object},{"round",number},{"max_rounds",number},
            {"active_step",text},{"awaiting",wait},{"dependency_status",text},{"dependency_candidate",text},{"execution_operation",resource},{"progress",object},{"can_review",flag},{"owned",flag},{"updated_at",text}});
        data=name=="list_tasks"?fields({{"tasks",list(task)},cursor}):task;
    } else if (name.ends_with("_model_task") || name=="list_model_tasks" || name=="update_model_lease" ||
               name=="submit_model_result" || name=="review_model_result") {
        auto model=fields({{"task_ref",resource},{"model_ref",version},{"world_boundary",snapshot},{"status",text},
            {"capability_id",text},{"task_category",text},{"input",any},{"candidate_id",text},{"candidate",typed},
            {"requester",ref("principal")},{"parent_task",resource},{"scope",object},{"provider",ref("principal")},
            {"claimed_by",ref("principal")},{"read_view",text},{"readings",object},{"review_note",text},{"adopted_result",typed},
            {"active_lease_token",text},{"revision",number},{"eligible_providers",list(ref("principal"))},
            {"assigned_provider",ref("principal")},{"held_by_caller",flag},{"requester_is_caller",flag},
            {"result",typed},{"execution",text},{"budget_ref",resource},{"metered_units",text},{"last_charge",text},{"reused_from",resource},{"adopted",flag},{"can_claim",flag},{"lease_expires_at_tick",number}});
        data=name=="list_model_tasks"?fields({{"items",list(model)},cursor}):model;
    } else if (name=="get_world_runtime" || name=="set_world_execution" || name=="request_world_advancement") {
        data=fields({{"instance_id",text},{"world_key",text},{"revision",number},{"world_time",number},{"stage",text},
            {"advancing",flag},{"resident",flag},{"entity_count",number},{"clients",number},{"storage",text},
            {"active_actions",any},{"advanced_steps",number},{"stopped",text},{"reason",text},{"conditions",array},{"observation",object}});
    } else if (name=="compile_definition" || name=="get_definition" || name=="register_definition") {
        const auto body=fields({{"content",typed},{"semantics",version},{"dependencies",list(ref("dependency"))}});
        data=name=="compile_definition"?
            fields({{"candidate",snapshot},{"body",body},{"canonicalization",text},{"content_id",text},{"evidence",list(version)}}):
            fields({{"reference",version},{"body",body},{"canonicalization",text},{"source_operation",resource}});
    } else if (name=="get_world_draft" || name=="create_world_draft" || name=="edit_world_draft" ||
               name=="create_draft_branch" || name=="merge_world_draft") {
        const auto draft=fields({{"draft",snapshot},{"content",typed},{"semantics",version},{"catalog",snapshot},
            {"dependencies",list(ref("dependency"))}});
        const auto edit=fields({{"draft",draft},{"changes",list(typed)},{"diagnostics",list(ref("error"))}});
        if (name=="merge_world_draft") {
            const auto merge=fields({{"base",snapshot},{"target",snapshot},{"source",snapshot},{"plan_id",text},
                {"resolved",number},{"conflicts",list(object)},{"preview",object}});
            data=Value(Value::Object{{"anyOf",Value(Value::Array{edit,merge})}});
        } else data=name=="edit_world_draft"?edit:draft;
    } else if (name=="validate_world_draft") {
        data=fields({{"reference",version},{"draft",snapshot},{"catalog",snapshot},{"semantics",version},
            {"execution_profile",version},{"outcome",text},{"checks",list(typed)},{"diagnostics",list(ref("error"))},
            {"bindings",list(typed)}});
    } else if (name=="preview_world") {
        data=fields({{"reference",version},{"draft",snapshot},{"validation",version},{"execution_profile",version},
            {"boundary",snapshot},{"recipe",typed},{"inputs",list(typed)},{"queries",list(typed)},
            {"results",list(typed)},{"sources",list(version)}});
    } else if (name=="publish_world") {
        data=fields({{"reference",version},{"draft",snapshot},{"definitions",list(version)},{"semantics",version},
            {"dependencies",list(ref("dependency"))},{"validation",version},{"preview",version},{"policies",list(version)}});
    } else if (name=="create_world") {
        data=fields({{"world",resource},{"instance",resource},{"branch",resource},{"release",version},
            {"boundary",snapshot},{"execution_profile",version}});
    } else if (name=="create_world_branch") {
        data=fields({{"world",resource},{"instance",resource},{"branch",resource},{"boundary",snapshot},
            {"source_branch",text},{"source_revision",number},{"world_key",text},{"revision",number}});
    } else if (name.ends_with("_history_change")) {
        data=fields({{"change_id",text},{"world",resource},{"source",text},{"checkpoint_id",text},{"branch",text},
            {"action_count",number},{"initial_time",number},{"world_time",number},{"revision",number},{"status",text}});
    } else if (name.ends_with("_branch_adoption") || name.ends_with("_world_migration")) {
        data=fields({{"target_branch",text},{"source_branch",text},{"plan_id",text},{"world",resource},
            {"edits",list(object)},{"compatible",flag},{"adopted",flag},{"target_release",version},
            {"source_release",version},{"definition_changes",any},{"revision",number}});
    } else if (name=="list_classes" || name.ends_with("_class_revision")) {
        auto row=fields({{"class_name",text},{"reference",object},{"definition",object}});
        data=name=="list_classes"?fields({{"items",list(row)},cursor}):row;
    } else if (name.ends_with("_resource_budget") || name=="list_resource_budgets") {
        const auto budget=fields({{"budget_ref",resource},{"source_ref",resource},{"parent_budget",resource},
            {"unit",text},{"mode",number},{"limit",number},{"available",number},{"consumed",number},
            {"direct_reserved",number},{"child_preallocated_reserved",number},{"deficit",number},
            {"reservations",list(object)},cursor});
        data=name=="list_resource_budgets"?fields({{"items",list(budget)},cursor}):budget;
    } else if (name=="list_extensions" || name.ends_with("_extension")) {
        const auto extension=fields({{"task_ref",resource},{"creator",ref("principal")},{"scope",object},
            {"extension_level",text},{"capability_id",text},{"model_id",text},{"model_version",text},
            {"parent_task_ref",resource},{"work_order",resource},{"workspace_writable",flag},{"target_draft",snapshot},{"workspace_ref",resource},{"target_platform",text},
            {"abi_version",text},{"toolchain",text},{"entry",text},{"inputs",list(text)},{"ports",list(text)},
            {"source_code",text},{"source_content_id",text},{"implementation_id",text},{"description",text},{"dependencies",list(ref("dependency"))},
            {"stage",text},{"built_artifact_ref",version},{"built_artifact_content_id",text},{"tested_artifact_content_id",text},
            {"test_inputs",array},{"diagnostics",list(text)},{"artifact_format",text}});
        const auto overview=fields({{"task_ref",resource},{"work_order",resource},{"workspace_writable",flag},{"implementation_id",text},{"capability_id",text},{"status",text},{"level",text},
            {"version",text},{"entry",text},{"inputs",list(text)},{"description",text},{"source_content_id",text},
            {"artifact_content_id",text},{"tested_content_id",text},{"dependencies",list(ref("dependency"))}});
        data=name=="list_extensions"?fields({{"items",list(overview)},cursor}):extension;
    } else if (name=="register_model") {
        data=fields({{"model_ref",version},{"capability_id",text},{"extension_level",text},{"source_task_ref",resource},
            {"source_content_id",text},{"implementation_id",text},{"artifact_content_id",text},{"description",text},{"dependencies",list(ref("dependency"))},
            {"test_inputs",array},{"test_passed",flag},{"adopted_world_releases",list(version)},{"artifact_format",text}});
    } else if (name=="list_provider_contracts" || name.ends_with("_provider_contract")) {
        const auto provider=fields({{"model_ref",version},{"capability_id",text},{"version",text},{"description",text},
            {"task_category",text},{"scope",object},{"owner",ref("principal")},{"providers",list(text)},
            {"input_schema",object},{"output_schema",object},{"enabled",flag},{"revision",number},{"can_manage",flag},{"can_claim",flag}});
        data=name=="list_provider_contracts"?fields({{"items",list(provider)},cursor}):provider;
    } else if (name=="submit_action" || name=="advance_action" || name=="get_action_result") {
        data=fields({{"operation_ref",resource},{"world_ref",resource},{"action",text},{"stage",text},{"from_task",object},
            {"operation",resource},{"world",resource},{"world_time",number},
            {"start_time",number},{"completion_time",number},{"cost",number},{"scope",object},{"first_revision",number},
            {"action_id",number},{"revision",number},{"model_artifacts",list(version)},{"reason",text}});
    } else if (name=="explain_operation") {
        data=fields({{"operation",resource},{"revision",text},{"tool",text},{"view",text},{"status",text},
            {"adoption_stage",text},{"can_recover",flag},{"can_read_result",flag},{"next",text},{"truncated",flag},
            {"decision",resource},{"boundaries",list(snapshot)},{"receipts",list(resource)},{"artifacts",list(version)},
            {"persistence",array},{"error",object},{"wait",object},{"related",list(object)},{"children",list(resource)}});
    } else if (name=="get_connection_endpoints") {
        data=fields({{"world_key",text},{"revision",number},{"package",flag},{"actions",array},{"objects",array},cursor});
    } else if (name.ends_with("_world_connection") || name.ends_with("_external_connection")) {
        data=fields({{"connection_id",text},{"kind",text},{"source",text},{"target",text},{"plan_id",text},
            {"source_definition",text},{"target_definition",text},{"revision",number},{"active",flag},{"available",flag},
            {"input_action",object},{"source_action",object},{"target_action",object},{"input_schema",object},
            {"operation_contracts",object},{"operations",list(text)},{"can_manage",flag},{"provider_id",text},{"target_system",text},
            {"can_submit",flag},{"can_input",flag},{"can_respond",flag},{"operation_count",number},{"pending_count",number},{"operations_version",text}});
    } else if (name.ends_with("_connection_operation") || name.ends_with("_external_operation") || name=="submit_external_input") {
        data=fields({{"operation_id",text},{"connection_id",text},{"kind",text},{"status",text},{"pending",array},
            {"source_revision",number},{"target_revision",number},{"input",any},{"result",any},{"adopted_value",any}});
    } else if (name=="list_application_bindings" || name.ends_with("_application_binding")) {
        const auto application=fields({{"binding_id",text},{"app_id",text},{"instance_id",text},{"app_config_version",text},
            {"can_trigger_advance",flag},{"can_trigger_completion",flag},{"open",flag},{"owner",text},
            {"purpose",text},{"requirements",array},{"observation_policy",any}});
        data=name=="list_application_bindings"?fields({{"items",list(application)},cursor}):application;
    } else if (name=="reveal_subscription") {
        data=fields({{"position",number},{"prior_position",number},{"visible_summary",text},{"revision",number}});
    } else if (name=="close_subscription") {
        data=fields({{"subscription_id",text},{"closed",flag}});
    } else if (name=="list_subscriptions" || name.ends_with("_subscription")) {
        const auto position=fields({{"cursor_id",text},{"subscription_id",text},{"app_binding_id",text},
            {"mode",text},{"view_version",text},{"continuous_ack_pos",number},{"delivered_through",number},
            {"delivered_revision",number},{"snapshot_position",number},{"holes",array},{"out_of_order_acked",array},
            {"last_state_revision",number},{"transport_acked_pos",number},{"applied_acked_pos",number},
            {"playback_acked_pos",number},{"last_network_seq",number},{"playback",array},
            {"next_position",number},{"allow_out_of_order_ack",flag},{"author",flag}});
        const auto event=fields({{"delivery_id",text},{"position",number},{"revision",number},
            {"visible_summary",text},{"event",object}});
        data=name=="list_subscriptions"?fields({{"items",list(position)},cursor}):
            name=="read_subscription"?fields({{"subscription_id",text},{"mode",text},{"events",list(event)},{"state",any},
                {"state_revision",number},{"latest_position",number},{"next_position",number},{"has_event_gap",flag},
                {"missing_from",number},{"missing_to",number},{"recovery",text},{"cursor",position},
                {"state_cursor",text},{"aligned_position",number}}):position;
    } else if (name=="list_change_candidates") {
        data=fields({{"scope",text},{"initialized",flag},{"policy_revision",number},{"candidates",list(fields({
            {"candidate",resource},{"revision",number},{"category",text},{"state",text},{"part_count",number}}))},cursor});
    } else if (name=="get_change_candidate" || name=="propose_adoption_policy" || name=="propose_objective") {
        data=fields({{"candidate_ref",resource},{"revision",number},{"submitted_world_revision",number},{"objective",version},{"automatic",flag},{"activated",flag},{"reason",text},
            {"parts",list(object)},{"pending",flag},{"adopted",flag},{"validation_passed",flag},
            {"validation_evidence_id",text},{"preview_policy_context",object},{"revision_history",array},
            {"reviews",list(object)},{"policy_revision",number},{"adoption",object}});
    } else if (name=="resolve_adoption_policy") {
        data=fields({{"initialized",flag},{"policy_revision",number},{"sources",array},{"conflicts",list(text)},
            {"rule",object},{"local",object},{"status",text},{"effective_mode",text},{"effective_budget",number},
            {"effective_constraints",list(text)},{"inherited_fields_trace",list(text)},{"overridden_fields_trace",list(text)},
            {"affected_scope",text},{"missing_configuration",any},{"is_preview",flag}});
    } else if (name=="confirm_adoption_policy") {
        data=fields({{"confirmation_ref",resource},{"candidate_ref",resource},{"candidate_revision",number},
            {"policy_ref",version},{"author",ref("principal")},{"permission_fact",object},{"confirmed_content_id",text}});
    } else if (name=="initialize_adoption_policy" || name=="adopt_change") {
        data=fields({{"outcome",number},{"adoption_stage",text},{"decision_ref",resource},{"world_revision",number},
            {"remaining_approvals_needed",number},{"reused_existing_review",flag},{"reused_validation",flag},
            {"recovered_from_existing",flag},{"awaiting",text},{"activated",flag},{"objective",version}});
    } else if (name=="review_change") {
        data=fields({{"decision_ref",resource},{"candidate_ref",resource},{"candidate_revision",number},
            {"covered_part_ids",list(text)},{"approved_part_diff_digests",list(object)},{"reviewer",ref("principal")},
            {"approved",flag},{"revoked",flag},{"expires_at",text}});
    } else if (name=="revoke_change_review") {
        data=fields({{"decision",resource},{"revoked",flag},{"effective_scope",text},{"adoption",object}});
    } else if (name=="list_operations") {
        data=fields({{"items",list(ref("operation"))},cursor});
    } else if (name=="list_control_intents" || name=="get_control_binding" || name.ends_with("_control_change") ||
               name.ends_with("_control_intent")) {
        data=fields({{"actor_id",number},{"bound",flag},{"binding_id",text},{"revision",number},{"world_revision",number},
            {"pending",array},{"binding",object},{"can_decide",flag},{"can_propose",flag},{"intents",list(object)},
            {"plan_id",text},{"applicable",flag},{"action_id",number},{"action_state",text}});
    } else if (name.ends_with("_data_retention")) {
        data=fields({{"checkpoint_id",text},{"content_id",text},{"world_key",text},{"storage_revision",number},
            {"plan_id",text},{"retention_id",text},{"stage",text},{"online_readable",flag},{"blockers",list(text)}});
    } else if (name.starts_with("list_")) data=fields({{"items",array},cursor});
    Value::Object definitions{
        {"principal",Object({{"authority",text},{"subject",text}},{"authority","subject"})},
        {"resource",Object({{"authority",text},{"kind",text},{"id",text}},{"authority","kind","id"})},
        {"snapshot",Object({{"resource",resource},{"revision",text}},{"resource","revision"})},
        {"version",Object({{"resource",resource},{"version",text},{"content_id",text}},{"resource","version","content_id"})},
        {"typed",Object({{"schema",version},{"value",any}},{"schema","value"})},
        {"dependency",Object({{"role",text},{"reference",version}},{"role","reference"})},
        {"error",Object({{"category",text},{"code",text},{"phase",text},{"targets",list(resource)},
            {"reason",text},{"details",typed},{"recovery",list(object)}},{"category","code","phase","targets","reason","recovery"})},
        {"operation",fields({{"operation",resource},{"revision",text},{"principal",ref("principal")},{"tool",text},
            {"input_identity",text},{"status",text},{"cancel_requested",flag},{"cancel_operation",resource},
            {"wait",object},{"artifacts",list(version)},{"adoption",object},{"persistence",array},
            {"error",ref("error")},{"children",array},{"recovery_operation",resource}})}
    };
    auto schema=Object({{"contract_version",Choice({"1"})},{"operation",ref("operation")},
        {"data",Object({{"schema",version},{"value",std::move(data)}},{"schema","value"})},
        {"error",ref("error")}},{"contract_version"});
    std::get<Value::Object>(schema.data).emplace_back("$defs",Value(std::move(definitions)));
    return schema;
}

inline Value Arguments(const Contract& entry) {
    const auto resource=Object({{"authority",Type("string")},{"kind",Type("string")},{"id",Type("string")}},
        {"authority","kind","id"});
    const auto version=Object({{"resource",resource},{"version",Type("string")},{"content_id",Type("string")}},
        {"resource","version","content_id"});
    const auto snapshot=Object({{"resource",resource},{"revision",Type("string")}},{"resource","revision"});
    const auto integer=Value(Value::Object{{"oneOf",Value(Value::Array{
        Type("integer"),Value(Value::Object{{"type",Value("string")},{"pattern",Value("^-?(0|[1-9][0-9]*)$")}})})}});
    Value::Object fields;
    Value::Array required;
    const auto objective_conditions=[&]() {
        const auto op=Choice({"eq","ne","lt","lte","gt","gte"});
        const auto predicate=Object({{"field_id",integer},{"op",op},{"value",Value(Value::Object{})},
            {"tolerance",Type("number")}},{"field_id","op","value"});
        const auto subjects=Value(Value::Object{{"type",Value("array")},{"items",integer},
            {"minItems",DecI64(1)},{"maxItems",DecI64(4096)}});
        const auto row=Object({{"metric",Choice({"field","present","time","revision","relations",
            "count","min","max","sum","mean","all","any"})},{"entity_id",integer},{"field_id",integer},
            {"from",integer},{"to",integer},{"label",Type("string")},{"type_id",integer},
            {"entities",subjects},{"where",predicate},{"op",op},{"value",Value(Value::Object{})},
            {"tolerance",Type("number")}},{"op","value"});
        return Value(Value::Object{{"type",Value("array")},{"items",row},{"minItems",DecI64(1)},{"maxItems",DecI64(256)}});
    };
    const auto field_schema=[&](std::string_view word) -> Value {
        if (word=="objective" || word=="expected_artifact" || word=="expected_active") return version;
        if (word=="initialize" || word=="apply_if_automatic") return Type("boolean");
        if (word=="expected_source") return Type("string");
        if (word=="objective_id" || word=="active_id") return Type("string");
        if (entry.name=="evaluate_objective" && word=="interval")
            return Object({{"start",integer},{"end",integer},{"start_revision",integer},{"mode",Choice({"all","any"})}},{"start","end"});
        if (word=="world" && (entry.name=="evaluate_objective" || entry.name=="request_world_advancement")) return resource;
        if (entry.name=="check_compatibility" && word=="reference") return version;
        if (entry.name=="check_compatibility" && word=="requirements")
            return Object({{"availability",Type("string")},{"contract",computation::ModelContract::Schema()},{"ports",Type("array")},{"mapping",Type("object")},
                {"dependencies",Type("array")},{"properties",Type("object")},{"parameters",Value(Value::Object{})},
                {"task_input",Value(Value::Object{})},{"task_output",Value(Value::Object{})},
                {"source",Type("object")},{"goal",Type("object")},{"constraint",Type("object")}}, {});
        if (word=="lookup") return Value(Value::Object{{"oneOf",Value(Value::Array{
            Object({{"operation",resource}},{"operation"}),
            Object({{"tool",Type("string")},{"business_key",Type("string")}},{"tool","business_key"})})}});
        if (word=="operation" && entry.name.ends_with("_operation") && entry.name!="submit_external_operation") return resource;
        if (entry.name=="explain_operation" && word=="view") return Choice({"author","actor"});
        if (entry.name=="explain_operation" && word=="depth") return Type("integer");
        if (entry.name=="list_operations" && (word=="tool" || word=="status")) return Type("string");
        if (entry.name=="recover_operation" && word=="expected_revision") return Type("string");
        if (entry.name=="submit_external_operation" && (word=="input" || word=="result")) return Value(Value::Object{});
        if (entry.name=="submit_external_operation" && (word=="operation_id" || word=="operation")) return Type("string");
        if (entry.name.ends_with("_connection") && (word=="input_schema" || word=="operation_contracts")) return Type("object");
        if (entry.name.ends_with("_connection") && word=="expected_revision") return integer;
        if (entry.name=="submit_external_input" && word=="revision") return integer;
        if (entry.name=="query_world" && (word=="world" || word=="query" || word=="view")) {
            auto ref=Object({{"authority",Type("string")},{"kind",Type("string")},{"id",Type("string")}},
                {"authority","kind","id"});
            auto schema=Object({{"resource",ref},{"content_id",Type("string")},{"version",Type("string")}},
                {"resource","version","content_id"});
            if (word=="world") return Object({{"resource",ref},{"revision",Type("string")}},{"resource","revision"});
            else if (word=="query") {
                const auto text=Type("string"),number=Type("integer"),object=Type("object");
                const auto identifiers=Value(Value::Object{{"type",Value("array")},{"items",integer}});
                const auto member=Object({{"id",text},{"query",object}},{"id","query"});
                const auto metrics=Object({{"id",text},{"field_id",integer},{"op",Choice({"count","present","true_count",
                    "sum","mean","min","max","deviation"})}},{"id","op"});
                auto value=Object({{"op",Choice({"status","checkpoints","compare","fields","entity","entities","relations",
                    "event","events","causes","transitions","rehearsal","pending","cognition","sample","rules","definition","route","neighbors",
                    "agents","types","resolution","aggregate","model","group"})},
                    {"revision",integer},{"checkpoint_id",text},{"from_checkpoint",text},{"at_time",integer},
                    {"query",object},{"depth",number},{"limit",number},{"cursor",text},{"filter",object},
                    {"field_id",integer},{"entity_id",integer},{"actor_id",integer},{"population",integer},{"rule_id",integer},
                    {"model_id",text},{"artifact_id",text},{"model_role",Choice({"primary","select","compare","require","disagree","task"})},
                    {"decisions",Value(Value::Object{{"type",Value("array")},{"minItems",DecI64(1)},{"maxItems",DecI64(128)},
                        {"items",Object({{"revision",integer},{"action_id",integer},{"supply",object}},{"revision"})}})},
                    {"participant_role",text},{"directive_id",text},{"decision_source",Choice({"player","companion","takeover","autonomous"})},
                    {"before",identifiers},{"after",identifiers},{"changes_only",Type("boolean")},
                    {"fields",identifiers},{"from",integer},{"to",integer},{"label",text},{"max_cost",integer},
                    {"other_id",integer},{"type_id",integer},{"direction",Choice({"out","in","both"})},
                    {"stage",Choice({"active","scheduled","open","expired","cancelled","closed","all"})},
                    {"costs",object},{"cost_property",text},{"exclude",identifiers},{"timing",Choice({"snapshot","earliest"})},{"depart_after",integer},{"space",object},{"consistency",Choice({"pinned","live"})},
                    {"group_by",Value(Value::Object{{"type",Value(Value::Array{Value("integer"),Value("string")})}})},
                    {"measures",Value(Value::Object{{"type",Value("array")},{"items",metrics}})},
                    {"items",Value(Value::Object{{"type",Value("array")},{"items",member},{"minItems",DecI64(1)},{"maxItems",DecI64(32)}})}},
                    {"op"});
                return Object({{"schema",schema},{"value",std::move(value)}},{"schema","value"});
            } else return Object({{"schema",schema},{"value",Choice({"author","actor"})}},{"schema","value"});
        }
        if (entry.name=="list_capabilities" && word=="include_model") return Type("boolean");
        if (entry.name=="list_capabilities" && (word=="categories" || word=="ports"))
            return Value(Value::Object{{"type",Value("array")},{"items",Type("string")}});
        if (entry.name=="list_capabilities" && (word=="availability" || word=="version" || word=="capability_id")) return Type("string");
        if (entry.name=="create_checkpoint" && word=="world") return snapshot;
        if (entry.name=="create_checkpoint" && word=="destination")
            return Object({{"schema",version},{"value",Type("string")}},{"schema","value"});
        if (entry.name=="restore_checkpoint" && word=="target") return snapshot;
        if (entry.name.ends_with("_checkpoint") || word=="checkpoint") return version;
        if (word=="expected_storage_revision") return integer;
        if (word=="expected_limit" || word=="new_limit" || (entry.name=="create_resource_budget" && word=="limit")) return integer;
        if (word=="derivation_mode") return Choice({"preallocated","shared"});
        if (word=="budget") return resource;
        if (word=="budget_id" || word=="parent_budget_id" || word=="unit") return Type("string");
        if (word=="expected_candidate_revision" || word=="expected_policy_revision" || word=="required_approvals" ||
                 word=="single_budget_limit" || word=="auto_adopt_max_budget" || word=="max_allowed_budget") return integer;
        if (entry.name.ends_with("_control_change") && word=="mode") return Choice({"exclusive","collaborative","priority"});
        if (entry.name.ends_with("_control_change") && word=="in_flight") return Choice({"wait","transfer"});
        if (entry.name=="decide_control_intent" && word=="decision") return Choice({"execute","reject","withdraw"});
        if (word=="binding_revision" || word=="world_revision" || (entry.name.ends_with("_control_change") && word=="until")) return integer;
        if (word=="intent_id" || word=="proposer_id" || word=="new_controller_id" ||
                 word=="new_binding_id" || word=="expected_binding_id") return Type("string");
        if (entry.name=="propose_control_intent" && word=="action")
            return Object({{"rule_id",integer},{"target",integer},{"parameters",Value(Value::Object{{"oneOf",Value(Value::Array{integer,Type("object")})}})},{"cancel_action",integer}},{});
        if (word=="priority_order" || (entry.name.ends_with("_control_change") && word=="rule_ids"))
            return Value(Value::Object{{"type",Value("array")},{"items",word=="rule_ids"?integer:Type("string")},{"minItems",DecI64(1)}});
        if (word=="mode" && entry.name=="propose_adoption_policy") return Choice({"manual_confirm","auto_adopt"});
        if (word=="approved" || word=="require_current_role" || word=="allow_revocation" || word=="allow_model_proposal") return Type("boolean");
        if (word=="part_ids") return Value(Value::Object{{"type",Value("array")},{"items",Type("string")},{"minItems",DecI64(1)}});
        if (word=="candidate" || word=="confirmation" || (word=="decision" && entry.name=="revoke_change_review")) return resource;
        if (word=="candidate_id" || word=="decision_id" || word=="content_id" || word=="expires_at" || word=="category") return Type("string");
        if (word=="inherits_from") return version;
        if (word=="interrupt_actions" || word=="continue_on_result" || word=="evaluate" || word=="background" || word=="confirm" || word=="require_process_fault_isolation" || word=="require_controlled_memory" || (word=="release" && entry.name.ends_with("control_change")) ||
            word=="can_trigger_advance" || word=="can_trigger_completion" || word=="allow_out_of_order_ack" ||
            word=="can_read_hidden_author_reason") return Type("boolean");
        if (entry.name=="merge_world_draft" && word=="op") return Choice({"plan","apply"});
        if (entry.name=="merge_world_draft" && (word=="target_draft" || word=="branch_draft")) return snapshot;
        if (entry.name=="merge_world_draft" && word=="resolutions")
            return Value(Value::Object{{"type",Value("object")},{"additionalProperties",Choice({"target","source"})}});
        if (word=="base_draft") return resource;
        if (word=="op" && entry.name=="submit_external_operation") return Choice({"submit","complete","reject","withdraw"});
        if (word=="connection_id" || word=="search" || word=="target_system" || word=="record_id" ||
                 word=="provider_id" || word=="raw_unit" || word=="expected_unit" || word=="unique_identity" ||
                 word=="source_branch" || word=="target_branch" || word=="source_world" || word=="target_world") return Type("string");
        if (word=="unit_divisor" || word=="occurred_tick" || word=="received_tick") return integer;
        if (word=="operation_contracts") return Type("object");
        if (word=="operations" && entry.name.ends_with("_external_connection"))
            return Value(Value::Object{{"type",Value("array")},{"items",Type("string")},{"maxItems",DecI64(128)}});
        if (word=="source_action" || word=="target_action" || word=="input_action")
            return Object({{"rule_id",Value(Value::Object{})},{"actor",Value(Value::Object{})},
                {"target",Value(Value::Object{})},{"parameters",Value(Value::Object{})}},{"rule_id","actor"});
        if (entry.name=="create_application_binding" && word=="requirements") {
            auto item=Object({{"kind",Choice({"field","view","role","action","clock","model","layer","package"})},
                {"id",Type("string")},{"type",Type("string")},{"unit",Type("string")},{"semantic",Type("string")},
                {"visibility",Type("string")},{"content_id",Type("string")},{"projection",Type("string")},{"version",Type("string")},{"contract",computation::ModelContract::Schema()}},{"kind","id"});
            return Value(Value::Object{{"type",Value("array")},{"items",std::move(item)},{"maxItems",DecI64(128)}});
        }
        if (word=="mode" && entry.name=="create_subscription") return Choice({"events","state","both"});
        if (word=="position" || word=="ack_position" || word=="media_channel" || word=="network_seq" ||
                 word=="state_revision" || word=="segment" || word=="from_position") return integer;
        if (word=="rebase" || word=="cumulative" || word=="restart" || word=="complete") return Type("boolean");
        if (word=="subscription_id" || word=="state_cursor" || word=="cursor_id" ||
                 word=="visible_summary" || word=="view_version" || word=="app_binding_id" ||
                 word=="purpose" || word=="app_config_version" || word=="app_id") return Type("string");
        if (word=="ack_stage") return Choice({"transport","applied","playback"});
        if (word=="actions") {
            auto action=Object({{"op",Choice({"step","act","cancel"})},{"action_id",Value(Value::Object{})},{"rule_id",Value(Value::Object{})},
                {"actor",Value(Value::Object{})},{"target",Value(Value::Object{})},{"parameters",Value(Value::Object{})}},{"op"});
            return Value(Value::Object{{"type",Value("array")},{"items",std::move(action)},{"minItems",DecI64(1)},{"maxItems",DecI64(1000)}});
        }
        if (word=="draft" && (entry.name=="edit_world_draft" || entry.name=="preview_world" ||
            entry.name=="validate_world_draft" || entry.name=="publish_world" || entry.name=="compile_definition")) return snapshot;
        if (word=="proposal") return Type("object");
        if (word=="preview_id") return Type("string");
        if (word=="steps" && entry.name.ends_with("world_draft"))
            return Value(Value::Object{{"type",Value("integer")},{"minimum",DecI64(1)},{"maximum",DecI64(1000)}});
        if (word=="description" || word=="cursor") return Type("string");
        if (word=="limit") return Type("integer");
        if (word=="dependencies" && entry.name=="update_extension") {
            auto dependency=Object({{"role",Value(Value::Object{{"type",Value("string")},
                {"pattern",Value("^input:[a-zA-Z_][a-zA-Z0-9_]{0,47}$")}})},{"reference",version}},{"role","reference"});
            return Value(Value::Object{{"type",Value("array")},{"items",std::move(dependency)},{"maxItems",DecI64(16)}});
        }
        if (word=="tests" && entry.name=="test_extension") {
            auto scalar=Value(Value::Object{{"type",Value(Value::Array{Value("number"),Value("string"),Value("boolean")})}});
            auto args=Value(Value::Object{{"type",Value("array")},{"items",scalar},{"minItems",DecI64(0)},{"maxItems",DecI64(16)}});
            auto sample=Object({{"args",std::move(args)},{"expected",scalar}},{"args","expected"});
            return Value(Value::Object{{"type",Value("array")},{"items",std::move(sample)},{"minItems",DecI64(1)},{"maxItems",DecI64(256)}});
        }
        if (word=="class_id" || word=="class_name" || word=="version") return Type("string");
        if (word=="parents") {
            auto parent=Object({{"role",Choice({"parent","trait"})},{"reference",version}},{"role","reference"});
            return Value(Value::Object{{"type",Value("array")},{"items",std::move(parent)},{"maxItems",DecI64(8)}});
        }
        if (word=="inherit_defaults") {
            auto item=Object({{"component",Type("string")},{"id",Type("string")}},{"component","id"});
            return Value(Value::Object{{"type",Value("array")},{"items",std::move(item)}});
        }
        if (word=="fields" && entry.name=="create_class_revision") {
            auto scalar=Value(Value::Object{{"type",Value(Value::Array{Value("number"),Value("string"),Value("boolean")})}});
            auto item=Object({{"component",Type("string")},{"id",Type("string")},
                {"type",Choice({"integer","number","boolean","string"})},{"unit",Type("string")},{"default",scalar},
                {"min",Type("number")},{"max",Type("number")},{"allowed",Value(Value::Object{
                    {"type",Value("array")},{"items",scalar}})}},{"component","id","type","unit","default"});
            return Value(Value::Object{{"type",Value("array")},{"items",std::move(item)}});
        }
        if (word=="reference" || word=="target_release" || (word=="release" && entry.name=="create_world")) return version;
        if (word=="world" && entry.name.ends_with("_world_migration")) return resource;
        if (word=="from_task") return Object({{"task",resource},{"completion_id",Type("string")},
            {"expected_plan_revision",integer},{"ports",Value(Value::Object{{"type",Value("object")},{"additionalProperties",Type("string")}})}},
            {"task","completion_id","expected_plan_revision","ports"});
        if (word=="parent_task") return resource;
        if (word=="target_draft" || (word=="world" && (entry.name=="request_model_task" || entry.name=="submit_action" || entry.name=="advance_action"))) return snapshot;
        if ((word=="artifact" && entry.name=="register_model") || word=="expected_model" ||
            (word=="model" && (entry.name=="request_model_task" || entry.name=="set_provider_contract"))) return version;
        if (word=="result" && entry.name=="submit_model_result")
            return Object({{"schema",version},{"value",Value(Value::Object{})}},{"schema","value"});
        if (word=="extension_level") return Choice({"L3_MODEL","L4_CORE_SEMANTICS"});
        if (word=="toolchain") return Choice({"worldloom_scalar","wasm_c_subset","native_cxx","worker_cxx"});
        if (word=="target_platform") return Choice({"portable","wasm32","native_shared","worker_process"});
        if (word=="abi_version") return Choice({"1"});
        if (word=="inputs" && entry.name=="create_extension")
            return Value(Value::Object{{"type",Value("array")},{"items",Type("string")},{"minItems",DecI64(0)},{"maxItems",DecI64(16)}});
        if (word=="command" && entry.name=="update_model_lease") return Choice({"renew","release"});
        if (word=="lease_seconds") return Value(Value::Object{{"type",Value("integer")},{"minimum",DecI64(1)}});
        if (word=="read_view") return Choice({"model_read_scope"});
        if (word=="readings" && entry.name=="request_model_task") {
            const auto field=Object({{"entity_id",integer},{"field_id",integer}},{"entity_id","field_id"});
            const auto source=Value(Value::Object{{"anyOf",Value(Value::Array{field,Choice({"time","revision"})})}});
            const auto ports=Value(Value::Object{{"type",Value("object")},{"additionalProperties",source}});
            return Object({{"view",Choice({"author","actor"})},{"ports",ports}},{"view","ports"});
        }
        if (word=="execution" && entry.name=="request_model_task") return Choice({"leased","host"});
        if (word=="reuse" && entry.name=="request_model_task") return Type("boolean");
        if (word=="input" && entry.name=="request_model_task") return Value(Value::Object{});
        if (word=="input_schema" || word=="output_schema") return Type("object");
        if (word=="providers") return Value(Value::Object{{"type",Value("array")},{"items",Type("string")},
            {"minItems",DecI64(1)},{"maxItems",DecI64(64)}});
        if (word=="decision" && entry.name=="review_model_result") return Choice({"accept","revise","reject"});
        if (word=="enabled") return Type("boolean");
        if (entry.name=="reassign_model_task" && word=="expected_revision") return integer;
        if (entry.name=="reassign_model_task" && word=="open") return Type("boolean");
        if (word=="provider" && (entry.name=="request_model_task" || entry.name=="reassign_model_task"))
            return Object({{"authority",Type("string")},{"subject",Type("string")}},{"authority","subject"});
        if (word=="model_task" || word=="extension_task")
            return Object({{"authority",Type("string")},{"kind",word=="model_task"?Choice({"model_task"}):Choice({"extension_task"})},
                         {"id",Type("string")}},{"authority","kind","id"});
        if (word=="lease_token" || word=="provider_capability" || word=="task_category" || word=="status" ||
                 word=="model_version" || word=="entry") return Type("string");
        if (word=="command" && entry.name=="advance_action") return Choice({"pause","resume","cancel","complete"});
        if (word=="view" && entry.name=="get_action_result") return Choice({"player","author"});
        if (word=="long_action") return Type("boolean");
        if (word=="assignee" && entry.name=="control_task")
            return Object({{"authority",Type("string")},{"subject",Type("string")}},{"authority","subject"});
        if (word=="command") return Choice({"start","pause","resume","cancel","complete","approve","reject",
            "nominate","accept_handoff","decline_handoff","withdraw_handoff","recall_task"});
        if (word=="stage" || word=="expected_stage") return Choice({"active","suspended","unloaded","archived"});
        if (word=="disconnect") return Type("boolean");
        if (entry.name=="query_entity" && (word=="revision" || word=="at_time")) return integer;
        if (entry.name=="query_entity" && word=="fields")
            return Value(Value::Object{{"type",Value("array")},{"items",integer},{"minItems",DecI64(1)},{"maxItems",DecI64(512)}});
        if (word=="view" && (entry.name=="evaluate_objective" || entry.name=="register_objective" || entry.name=="query_entity")) return Choice({"actor","author"});
        if (word=="mode" && (entry.name=="evaluate_objective" || entry.name=="register_objective")) return Choice({"all","any"});
        if (word=="title" || word=="intent" || word=="source_code" || word=="capability_id") return Type("string");
        if (word=="conditions") return objective_conditions();
        if (word=="output" || word=="completion_id") return Type("string");
        if (word=="program" || word=="repeat" || word=="completion") {
            const auto criterion=Object({{"step",Type("string")},{"path",Type("array")},
                {"op",Choice({"present","absent","eq","ne","lt","lte","gt","gte","count","at_least","at_most","contains"})},
                {"value",Value(Value::Object{})},{"tolerance",Type("number")}},{"path","op"});
            const auto gate=Object({{"mode",Choice({"all","any"})},{"conditions",Value(Value::Object{
                {"type",Value("array")},{"items",criterion},{"minItems",DecI64(1)},{"maxItems",DecI64(64)}})}},{"conditions"});
            if (word=="completion") {
                auto item=Object({{"step",Type("string")},{"path",Type("array")}},{"step","path"});
                auto contract=Object({{"criteria",gate},{"tools",Value(Value::Object{
                    {"type",Value("array")},{"items",Type("string")},{"minItems",DecI64(1)}})},
                    {"max_calls",Value(Value::Object{{"type",Value("integer")},{"minimum",DecI64(1)}})},
                    {"outputs",Value(Value::Object{{"type",Value("object")},{"additionalProperties",std::move(item)}})}},{});
                return contract;
            }
            if (word=="repeat") {
                auto item=Object({{"step",Type("string")},{"path",Type("array")},{"initial",Value(Value::Object{})}},
                    {"step","path","initial"});
                auto term=Object({{"absolute",Type("number")},{"relative",Type("number")}},{"absolute"});
                auto convergence=Object({{"terms",Value(Value::Object{{"type",Value("object")},{"additionalProperties",std::move(term)}})},
                    {"consecutive",Type("integer")}},{"terms"});
                auto policy=Object({{"from",Type("string")},{"convergence",std::move(convergence)},{"trigger",Choice({"manual","immediate","world_change"})},
                    {"max_rounds",Value(Value::Object{{"type",Value("integer")},{"minimum",DecI64(2)},{"maximum",DecI64(128)}})},
                    {"carry",Value(Value::Object{{"type",Value("object")},{"additionalProperties",std::move(item)}})},{"until",gate}},
                    {"trigger","max_rounds"});
                return policy;
            }
            const auto collect=Object({{"args",Type("array")},{"expected",Type("array")},
                {"lag",Type("integer")},{"weight",Type("array")}},{"args","expected"});
            const auto window=Object({{"collect",collect},{"samples",Type("integer")},{"mode",Choice({"all","any","at_least","consecutive"})},
                {"required",Type("integer")},{"spacing",Type("integer")},{"max_gap",Type("integer")},
                {"on_unmet",Choice({"stop","continue"})}},{"samples","mode"});
            auto step=Object({{"id",Type("string")},{"title",Type("string")},{"tool",Type("string")},{"window",window},
                {"arguments",Type("object")},{"select",Type("object")},{"when",gate},{"accept",gate},
                {"wait",Type("boolean")},{"approval",Choice({"author"})},{"review",Choice({"author"})}},{"id","tool","arguments"});
            return Value(Value::Object{{"type",Value("array")},{"items",std::move(step)},{"minItems",DecI64(1)},{"maxItems",DecI64(32)}});
        }
        if (entry.name=="create_application_binding" && word=="observation_policy")
            return Object({{"view",Choice({"actor","author"})},{"max_steps",integer},{"budget_ref",resource},
                {"queries",Value(Value::Object{{"type",Value("array")},{"items",Choice({"entity","entities","neighbors","aggregate","relations",
                    "route","fields","status","agents","pending","cognition","sample"})},{"minItems",DecI64(1)},{"maxItems",DecI64(16)}})}},
                {"queries","max_steps"});
        if (entry.name=="request_world_advancement" && word=="observation")
            return Object({{"view",Choice({"actor","author"})},{"query",Type("object")}},{"view","query"});
        if (entry.name=="request_world_advancement" && word=="until")
            return Object({{"mode",Choice({"all","any"})},{"view",Choice({"actor","author"})},
                {"conditions",objective_conditions()}},{"conditions"});
        if (word=="budget_ref") return resource;
        if (entry.name=="request_world_advancement" && word=="target_time") return integer;
        if (entry.name=="request_world_advancement" && word=="max_steps")
            return Value(Value::Object{{"type",Value("integer")},{"minimum",DecI64(1)},{"maximum",DecI64(100000)}});
        if (word=="max_steps") return Value(Value::Object{{"type",Value("integer")},{"minimum",DecI64(1)},{"maximum",DecI64(4096)}});
        if (word=="plan_steps" || word=="edits") return Type("array");
        return Value(Value::Object{});
    };
    auto remaining=entry.fields;
    while (!remaining.empty()) {
        auto word=remaining.substr(0,remaining.find(' '));
        remaining.remove_prefix(std::min(remaining.size(),word.size()+1));
        if (word.ends_with('!')) {
            word.remove_suffix(1);
            required.emplace_back(std::string(word));
        }
        fields.emplace_back(std::string(word),field_schema(word));
    }
    auto scope=Object({{"project",resource},{"world",resource},{"instance",resource},{"branch",resource},
        {"application_binding",resource}},{"project"});
    auto context=Value(Value::Object{{"type",Value("object")},{"properties",Value(Value::Object{
        {"scope",std::move(scope)},{"purpose",Type("string")},{"service_profile",version},
        {"budget_refs",Value(Value::Object{{"type",Value("array")},{"items",resource}})},
        {"parent_operation",resource},{"extensions",Type("array")},
        {"business_key",Type("string")},{"expected",Value(Value::Object{{"type",Value("array")},{"items",snapshot}})}})},
        {"required",Value(Value::Array{Value("scope"),Value("purpose"),Value("service_profile"),Value("expected"),Value("budget_refs")})}});
    Value input(Value::Object{{"type",Value("object")},{"properties",Value(std::move(fields))},{"required",Value(std::move(required))}});
    return Object({{"contract_version",Choice({"1"})},{"context",std::move(context)},{"input",std::move(input)}},
        {"contract_version","context","input"});
}

} // namespace worldloom::apps::workbench_contract
