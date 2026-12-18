#include "../worldloom-runtime/agent_protocol.hpp"
#include "authoring_trial.hpp"
#include "authoring_schema.hpp"
#include "workbench_contract.hpp"
#include "creation_roles.hpp"

#include <worldloom/core/json_schema.hpp>

#include <algorithm>
#include <array>
#include <initializer_list>
#include <istream>
#include <iostream>
#include <ostream>
#include <string_view>
#include <utility>

namespace worldloom::apps {
namespace {

using namespace core;
using Tools = external::McpRequestTools;
using Caller = Tools::Caller;
using Reply = Tools::Reply;
using sub_detail::DecI64;

constexpr std::string_view kRelease="worldloom_authoring_release";
constexpr std::string_view kDelivery="worldloom_authoring_delivery";
constexpr std::string_view kCatalog = "worldloom_authoring_catalog";
constexpr std::string_view kAgent = "worldloom_authoring_agent";
constexpr std::string_view kCompose = "worldloom_authoring_compose";
constexpr std::string_view kTrial = "worldloom_authoring_trial";
using namespace agent_protocol;

const auto& SessionTools() {
    static const auto tools = [] {
        const auto text = Type("string"), object = Type("object"), flag = Type("boolean");
        const auto id = Value(Value::Object{{"type",Value(Value::Array{Value("string"),Value("integer")})}});
        const auto steps = Value(Value::Object{{"type",Value("integer")},{"minimum",DecI64(1)},{"maximum",DecI64(1000)}});
        const auto edits = Value(Value::Object{{"type",Value("array")},{"items",object},{"minItems",DecI64(1)}});
        const auto trial_inputs = Value(Value::Object{{"type",Value("array")},{"items",object},{"maxItems",DecI64(1000)}});
        const auto play=PlayTool();
        const auto role_goal=*Member(*Member(play.schema,"properties"),"goal");
        const auto commands=RehearsalInput(role_goal);
        const auto rehearsal=RoleSequence(commands);
        const auto sequence=[](Value entry,int max_items) {
            return Value(Value::Object{{"type",Value("array")},{"items",std::move(entry)},{"maxItems",DecI64(max_items)}});
        };
        const auto coupling_node=Object({{"id",text},{"model",object},{"capability_id",text},{"readings",object},
            {"input",Value(Value::Object{})},{"initial",Type("number")},{"absolute",Type("number")},{"relative",Type("number")},
            {"path",Type("array")},{"provider",object},{"execution",Choice({"host","leased"})},{"reuse",flag}},
            {"id","model","capability_id","input","initial","absolute"});
        const auto coupling=Object({{"world",object},{"order",Choice({"simultaneous","sequential"})},
            {"nodes",sequence(coupling_node,16)},{"max_rounds",Type("integer")},{"consecutive",Type("integer")}},
            {"world","order","nodes","max_rounds"});
        const auto measurement=Value(Value::Object{{"anyOf",Value(Value::Array{id,
            Object({{"field",id},{"entity",id}},{"field"})})}});
        const auto measure=Object({{"inputs",sequence(measurement,16)},{"output",measurement},{"weight",measurement},
            {"entity",id},{"category",text},{"start",Type("integer")},{"end",Type("integer")},{"lag",Type("integer")},
            {"stride",Type("integer")},{"numeric",flag},{"distinct",flag},{"limit",Type("integer")}},{"inputs","output"});
        const auto graph=Object({{"content_id",text},{"prefix",text},{"action",text},{"population",Type("integer")},
            {"mode",Choice({"append","replace"})},{"fields",object},{"objects",object},{"attributes",object},
            {"relations",object},{"categories",object},{"clocks",object},{"arguments",object}},{"content_id"});
        const auto graphic=Object({{"board",text},{"board_title",text},{"title",text},{"content_id",text},
            {"fields",object},{"categories",object},{"relations",object}},{"content_id"});
        const auto endpoint=Object({{"objects",sequence(id,512)},{"category",text},{"capacity",Type("integer")},
            {"capacity_field",id},{"generated_only",Type("boolean")},{"key",id},{"where",object}},{});
        const auto price=Object({{"inputs",object},{"model",text},{"version",id},{"select",Choice({"latest"})},
            {"content_id",text},{"develop",object}},{"inputs"});
        const auto pairing=Object({{"from",endpoint},{"to",endpoint},{"opening",text},{"action",text},{"label",text},{"replace",Type("integer")},
            {"policy",Choice({"extend","rebalance"})},{"allow_self",Type("boolean")},{"schedule",object},
            {"limit",Type("integer")},{"minimum",Type("integer")},{"delay",Type("integer")},{"duration",Type("integer")},
            {"cost",price},{"computation",object},{"properties",object},{"cost_property",text}},{"from","to","label"});
        const auto peer=Object({{"id",text},{"model",text},{"version",id},{"content_id",text},{"develop",object},
            {"contract",object},{"select",Choice({"latest"})},{"role",Choice({"select","compare","require"})},{"when",text},
            {"inputs",object},{"required",flag},{"relative",Type("number")},{"absolute",Type("number")}},{"id","role"});
        const auto goal=Object({{"participants",sequence(peer,16)},{"id",text},{"model",text},{"contract",computation::ModelContract::Schema()},{"version",id},{"select",Choice({"latest"})},{"develop",object},{"commission",object},
            {"content_id",text},{"action",text},{"role",Choice({"actor","target"})},{"read_mode",Choice({"initial","current"})},{"resolve",Choice({"properties","dependencies"})},
            {"arguments",sequence(object,16)},{"parameter",Object({{"label",text},{"min",Type("integer")},{"max",Type("integer")}},{"label","min","max"})},
            {"entity",id},{"entities",sequence(id,512)},{"category",text},{"field",id},{"also",sequence(object,63)},
            {"via",sequence(Object({{"model",text},{"version",id},{"content_id",text}},{}),63)},
            {"population",Value(Value::Object{{"oneOf",Value(Value::Array{Type("integer"),object})}})},
            {"inputs",object},{"guard",Value(Value::Object{{"type",Value(Value::Array{Value("object"),Value("string")})}})},
            {"schedule",object},{"evolution",object},{"adaptation",object},{"replace",text},{"candidate",Type("boolean")},
            {"combine",Object({{"with",text},{"model",text},{"version",id},{"content_id",text},{"select",Choice({"latest"})},
                {"resolve",Choice({"dependencies","properties"})},{"inputs",object},{"develop",object}},{"with","inputs"})}},{"field"});
        const auto transitions=Object({{"id",text},{"version",id},{"description",text},{"entity",id},
            {"entities",sequence(id,512)},{"category",text},{"role",Choice({"actor","target"})},{"action",text},
            {"parameter",object},{"arguments",sequence(object,16)},{"schedule",object},{"guard",Value(Value::Object{})},
            {"population",Value(Value::Object{{"oneOf",Value(Value::Array{Type("integer"),object})}})},
            {"inputs",object},{"required",sequence(text,16)},{"operations",sequence(text,40)},
            {"constants",sequence(Value(Value::Object{}),24)},{"discover",flag},{"content_ids",sequence(text,512)},
            {"max_bindings",Type("integer")},{"max_candidates",Type("integer")},{"max_nodes",Type("integer")},
            {"select_match",object},{"replace",object},{"rows",sequence(Object({{"before",object},{"after",object}},
                {"before","after"}),32)}},{"id","rows"});
        const auto constraint=Object({{"id",text},{"phase",Choice({"state","transition"})},
            {"scope",Value(Value::Object{{"type",Value(Value::Array{Value("object"),Value("string")})}})},
            {"message",text},{"model",text},{"version",id},{"content_id",text},{"select",Choice({"latest"})},{"develop",object},{"commission",object},
            {"resolve",Choice({"properties","dependencies"})},{"inputs",object},{"replace",text}},{"id","phase","scope","message"});
        const auto route=Object({{"id",text},{"title",text},{"weight",Type("number")},{"timeline",sequence(object,1000)},
            {"targets",sequence(object,64)}},{"id","timeline"});
        const auto search=Object({{"variables",sequence(object,12)},{"targets",sequence(object,64)},
            {"routes",sequence(route,16)},{"balance",Choice({"average","worst"})},
            {"max_trials",Type("integer")},{"selection",text},{"mode",Choice({"match","nearest"})},{"timeline",sequence(object,1000)}},{});
        const auto monitor=Object({{"objective",object},{"active_id",text},{"expected_objective",object},
            {"when",Choice({"always","met","unmet"})},{"outcome",Choice({"require","prefer","ignore"})},
            {"samples",Type("integer")},{"spacing",Type("integer")},{"max_gap",Type("integer")}}, {});
        const auto type_use=Object({{"entity",id},{"category",text},{"origin",Choice({"all","initial","generated"})},
            {"class_ref",object},{"mapping",object},{"initialize",flag}},{"class_ref"});
        const auto variant=Object({{"id",text},{"title",text},{"type_bindings",sequence(type_use,512)},{"goals",sequence(goal,256)},{"edits",sequence(object,1024)},
            {"transitions",sequence(transitions,32)},{"graphs",sequence(graph,32)},{"graphics",sequence(graphic,24)},
            {"model_specs",sequence(object,64)},{"semantic_specs",sequence(object,64)},{"constraints",sequence(constraint,256)},
            {"pairings",sequence(pairing,128)}},{"id"});
        const auto patch=Object({{"op",Choice({"set","insert","remove","append"})},{"path",sequence(id,24)},
            {"expected",Value(Value::Object{})},{"value",Value(Value::Object{})}},{"op","path"});
        return std::array<Tool,7>{{
            {kCatalog,"按 section 读取职责内的创作资料。native_extensions 列出已安装的原生能力，作品在 native_extensions 中按 id 和 version 声明依赖。overview 列出可用分区，schema 支持 field 指定字段，world_models 需要 world_key。列表使用 limit 与 cursor 翻页。",
                Object({{"world_key",text},{"section",text},{"field",text},{"cursor",text},{"limit",Type("integer")}},{})},
            {kAgent,"brief 可用 personal=true 保存个人创作需求，或通过 assignee 委托协作方。可同时附上结构化创作目标，plan 与 commission 用 use_requirements 读取这组目标。revise_brief 可替换整组目标，clear_requirements 可清空。briefs 读取可见对话与协作身份。read_brief、comment、revise_brief、close_brief 按 brief_id 处理，写入还要 request_id 和 expected_brief_revision。受托身份在 plan、commission、offer 中引用 brief_id 和 expected_brief_revision，作品来源沿用委托。按结构化目标规划作品。map_graphic 按 proposal 的属性表将一项 graphics 映射到新作品。plan 的 graphics 数组可直接附加到目标视图。graphs 通过 content_id 和显式映射接入现有计算图，保留其精确模型依赖。目标中用 develop 按需开发，上游端口也可独立指定。commission 携 request_id 将提供者协作或 implementation 指定的扩展开发与接入编排为任务。couple 使用 solve 固定 world 修订、order 和 nodes，input 用 {$output:节点名} 引用读数，raw 为 true 时保留原类型。节点可用 readings.view 和 readings.ports 为其余端口读取固定实例修订上的属性、时间或修订号。path 从结果值向下取数。simultaneous 同步迭代，sequential 按列出顺序立即使用本轮已有读数。将返回的 program、repeat 和 completion 交给 create_task 后用 control_task 调度。synthesize 携带 model_spec，按端口、观测、常量和允许的运算推导可独立使用的公式，也可以设置 family 构建数值响应模型。plan 从具名对象表 seed、完整 proposal、world_key 或带 expected_revision 的 draft_id 开始，执行 edits，type_bindings 通过 class_ref 为指定 entity 或 category 及其未来成员采用类型。mapping 对应世界属性，initialize 为真时补齐缺失的开局属性。transitions 根据 before 和 after 状态表推导并接入各结果属性的模型，按 goals 接入领域计算，可用 contract 要求模型输入与输出，缺省按属性语义、单位、类型和数值范围连接。pairings 按容量、分组与可选成本模型构造关系分配规则，按 constraints 连接语义模型，按 tune 指定的参数范围、目标和行动序列寻优并独立运行。tune.timeline 的 act 可用 action_name、actor_name、target_name 指定确切名称，cancel 的 started_at 指向从 1 开始的启动步骤。tune.variables 可省略。monitor 指定作者视角的 objective 或 active_id。outcome 取 require、prefer 或 ignore，分别要求、偏好或不限制推演达到该目标。watch 携 request_id 创建观察任务，monitor.when 为 met 或 unmet，可用 samples、spacing、max_gap 规定连续观测，control_task 的 start 配合 continue_on_result 启动。任务符合条件时提交提议。tune.routes 项按 id 指定后续 timeline、可选 title 和各自 targets，先执行共同 timeline。每条路线都需满足必需目标。balance 为 average 时按各路线 weight 求加权平均，worst 取最大距离。compare_models 可用 goal 按从 1 开始的序号选一项计算，从目录比较该目标的不同模型。它替换这项计算的模型版本选择，可按 model、semantic 或 content_ids 筛选，variant 选择具体内容标识。另一种比较方式为 variants 可声明 1–16 种可组合编辑，每项有 id 和可选 title，各自追加 goals、edits 等操作，在共同起点与行动输入下比较。variant 可指定选择的 id，默认优先满足全部目标，再按加权距离、偏离项数、改动参数数和方案顺序选择。nearest 模式保留 required 为真的必需目标，alternatives 提供其他可行取舍。用 tune.selection 重新指定一项方案。rehearsals 可附具名角色行动序列，plan 和 inspect 将对应序列交给 compose.rehearse 使用。序列不写入世界定义。measure 可从实际推进过程采集按对象和时间配对的读数，返回可编辑的提案、依赖顺序和版本。stage 携原请求及 plan_id 送入原世界试运行。offer 需要 request_id，向作者提交可接手的提议。offer_receipt 按 offer_id 或本人提交时的 request_id 查询 pending、accepted、declined、withdrawn 及处理意见。原世界提议的 receipt.delivery 指明编辑批次去向，staged 为试运行，undone 为已撤销，superseded 为撤销后另有编辑，excluded 为应用时未选用，discarded 为已放弃，applied 为随编辑批次应用到原世界。重复处理需与原决定一致。list、inspect、withdraw 管理提议。preview_offer 用 offer_id 和 plan_id 独立推演。reconcile=true 时将提议合入当前世界开局、同一 draft_id 的 expected_revision 或当前画布 proposal。preview_ready 为假时，按 conflicts 中各 index 指定 resolutions 项，choice 选 current 或 offer，并带回 base_id。requires_offer 为真时须按当前开局另行提交候选。stage_offer 合并时要重复发送 reconcile、base_id、resolutions 和预览返回的 merge_id、preview_id。assessment 对比固定提议在原有和当前开局的读数，eligible 指明判据是否仍满足。stage_offer 由作者将对应提议中的明确编辑加入试运行。authorize 由作者用 offer_id 和 plan_id 确认接手资格，resolve 用同一对标识完成接手或退回。cancel 按 request_id 取消计算。契约见目录 planning。",
                Object({{"op",Choice({"map_graphic","plan","synthesize","couple","commission","watch","offer","offer_receipt","list","inspect","authorize","resolve","withdraw","stage","preview_offer","stage_offer","cancel",
                            "brief","briefs","read_brief","comment","revise_brief","close_brief"})},
                        {"solve",coupling},{"brief_id",text},{"expected_brief_revision",text},{"assignee",text},{"personal",flag},{"clear_requirements",flag},{"use_requirements",flag},{"title",text},{"note",text},
                        {"selection",sequence(id,128)},{"cursor",text},{"limit",Type("integer")},
                        {"request_id",text},{"offer_id",text},{"decision",Choice({"accepted","declined"})},
                        {"plan_id",text},{"base_id",text},{"intent",text},{"budget_ref",object},{"model_spec",object},
                        {"reconcile",flag},{"merge_id",text},{"preview_id",text},
                        {"resolutions",sequence(Object({{"index",Type("integer")},{"choice",Choice({"current","offer"})}},{"index","choice"}),1024)},
                        {"world_key",text},{"draft_id",text},{"expected_revision",text},{"proposal",object},
                        {"seed",Object({{"title",text},{"summary",text},{"fields",sequence(object,128)},
                            {"objects",sequence(Object({{"name",text},{"category",text},{"properties",object},{"class_ref",object},{"mapping",object}},{"name","properties"}),512)},
                            {"relation_fields",sequence(object,63)},{"links",sequence(object,2048)},{"laws",sequence(object,512)},{"actions",sequence(object,512)},
                            {"native_extensions",package::native::RequirementSchema()},{"step_links",sequence(object,512)},{"population",sequence(object,128)},{"semantics",object},{"gameplay",object},{"application",object},{"views",sequence(object,32)},
                            {"computation",object},{"clock",object}},{"title","summary","objects"})},
                        {"steps",steps},{"type_bindings",sequence(type_use,512)},{"monitor",monitor},{"tune",search},{"variants",sequence(variant,16)},{"variant",text},
                        {"compare_models",Object({{"goal",Type("integer")},{"semantic",text},{"model",text},{"content_ids",sequence(text,16)}},{"goal"})},{"measure",measure},{"graphics",sequence(graphic,24)},{"graphs",sequence(graph,32)},{"pairings",sequence(pairing,128)},{"edits",sequence(patch,1024)},{"model_specs",sequence(object,64)},
                        {"rehearsals",sequence(rehearsal,16)},{"goals",sequence(goal,256)},{"transitions",sequence(transitions,32)},{"constraints",sequence(constraint,256)},{"semantic_specs",sequence(object,64)}},{"op"})},
            {kCompose,"source 读取已保存的结构化蓝图和创作意图，不实例化依赖。query.format 取 proposal 时直接返回用于 define 的 proposal 和 intent。resume 省略 steps 时只读取开局，projection_only 为真，initial 为当前画面。define 直接保存完整蓝图，不推进时间。提供 proposal 和 request_id 创建新作品，修改时另带 draft_id 和 expected_revision。resolve_artifact 按完整制品版本取得可接入的模型、内容标识与平台依赖。直接给出 model_spec 时，用 native_extensions 声明所需扩展的 id 和 version。calculate 使用 arguments 按端口名求值，按 world_key 与 content_id 调用指定作品采用的计算，或在项目中指定 model_spec、目录 content_id 或已登记的 artifact 版本引用。sample 按 draft_id、expected_revision、query 读取保存的连续场或分页属性，也可指定 proposal 和 at_step。读取资源时 query 包含 entity、field、pages。分批编辑的 stage_pages 与最终 patch_pages 必须使用相同的 request_id、草稿、修订、对象和属性。把上批 stage 作为下批 query.stage。暂存过期后从首批重发。patch_pages 以 request_id 在指定草稿修订上提交 query 的 entity、field、entries，每项包含 page、slot、before 和 value，空值表示删除。properties 同时提交带 before 的属性改动。check_model 编译 model_spec 并运行已有用例。preview 在独立实例试跑完整 proposal。save 携 proposal、steps、preview_id、request_id 保存，新建作品不带草稿引用，更新传 draft_id 和 expected_revision。模型可按 content_id 从目录选取。opening 按草稿修订或 world_key 返回开局的 boundary，可用 query.op=fields、entities、relations、neighbors、aggregate 读取开局。计算申请的 world 使用返回的 boundary。resume 按草稿修订或世界读取开局，运行世界的开局带 definition_id 和试运行修订，rehearse 对提案、草稿、release_ref 或世界的独立开局重放 trial_inputs，按 role_id 选择观察角色。sequence 可接收一份具名序列，含 title、trial_inputs 及可选 role_id、view、query。角色行动可以指定 role_id、seat_id、as_agent，附上 rule_id 或目标 goal 或职责 directive，每项目标按 max_actions 重规划并执行 1 至 32 个行动。op 为 join、leave、prepare 或 act。prepare 带 interaction 按角色视图准备表单，act 可通过同一交互执行并用 parameters 替换参数。首次行动自动入席，withdraw_intent 撤回当前席位的签名。view 指定观察席位 seat_id 和 as_agent，query 在角色视野内筛选分页。空间世界包按 actor 和 rule_id 选择对象行为。",
                Object({{"op",Choice({"opening","preview","save","define","source","sample","stage_pages","patch_pages","resume","rehearse","check_model","calculate","resolve_artifact"})},{"steps",steps},
                        {"query",object},{"at_step",Type("integer")},
                        {"preview_id",text},{"request_id",text},{"intent",text},{"model_spec",object},{"native_extensions",package::native::RequirementSchema()},{"arguments",object},{"content_id",text},{"artifact",object},{"proposal",object},{"original",flag},
                        {"placement",Choice({"exact","nearby"})},{"sequence",rehearsal},{"release_ref",object},{"view",object},{"trial_revision",text},{"role_id",text},{"trial_inputs",commands},
                        {"world_key",text},{"draft_id",text},{"expected_revision",text}},
                       {"op"})},
            {kTrial,"open 读取指定 world_key，后续带回 draft_id 和 expected_revision。detail 选 summary 仅返回边界和操作状态。open 的 detail 选 edits 仅返回作者编辑与开局修订，可选 selection 读取运行中对象的来源。画布用 view.objects 指定 limit、after、search、category、pins、focus、depth、relation 和 link_after。canvas_window 返回范围与翻页位置。observe 对独立试运行执行 query，支持 fields、entities、relations、neighbors、aggregate、resolution、model、route、events、event、causes、transitions 和 group。用 events 查看试运行变化，event 读取单次修订，causes 指定 revision、entity_id、field_id 追溯输入。查询与 worldloom_query_world 使用相同筛选项，next_cursor 用于续读，draft_revision 是草稿修订。写入可用 request_id 去重，receipt 读取当前身份在该世界最近 256 项请求内的原操作回执。receipt_only 表示须重新 open 获取画布。edit 只向独立试运行添加 edits。kind=field 需 entity_id、field_id、value。scope=instance 仅改变当前实例，生成对象还要提供原世界返回的 birth_id。未指定 scope 的开局对象属性也会更新创作定义。整份作品编辑使用 kind=definition、expected=原 definition_id、value=新 proposal，以独立批次追加到当前试运行。支持撤销、重做、推进、试跑法则和重置模拟。sequence 接受 1 至 1000 个 trial_inputs，单项是 step、act 或 cancel。空间世界包通过 action_sets 列出可用对象、行为和约定。act 传递 rule_id、actor 及可选的 target、parameters，取消进行中行动时只传 cancel_action。作者通过 apply 或 discard 传回当前 confirmation_id 和 confirm，应用时只接收显式编辑。",
                Object({{"op",Choice({"open","edit","undo","redo","step","act","sequence","reset","sample","apply","discard","receipt","observe"})},{"detail",Choice({"full","summary","edits"})},{"selection",sequence(id,128)},{"confirmation_id",text},{"confirm",flag},{"request_id",text},{"query",object},
                        {"world_key",text},{"draft_id",text},{"expected_revision",text},{"intent_only",flag},
                        {"view",object},{"edits",edits},{"steps",steps},{"trial_inputs",trial_inputs},{"rule_id",id},{"cancel_action",id},{"actor",id},
                        {"target",id},{"parameters",agent_protocol::ParameterPayload()}},{"op","world_key"})},
            {kRelease,"publish 固定 draft_id 和 expected_revision，可带 trial_inputs。create 选择确切的 release_ref 和可选的 world_id。两项操作分别需要唯一的 request_id 和 confirm，重试使用相同的参数与编号。返回实际的操作和产物引用。",
                Object({{"op",Choice({"publish","create"})},{"request_id",text},{"confirm",flag},
                        {"draft_id",text},{"expected_revision",text},{"trial_inputs",trial_inputs},
                        {"release_ref",object},{"world_id",text}},{"op","request_id","confirm"})},
            {kDelivery,"targets 列出电脑与网页游戏包可用的系统。open 指定 request_id、target 以及可选的 system（host、windows、linux、both），并选择 proposal 与 preview_id、draft_id 与 expected_revision、release_ref 或 world_key。可指定 source_id 固定来源。read 指定 transfer_id 和 offset，按 next_offset 续取 data_base64，直至 done。close 释放交付。每次读取延长十分钟。",
                Object({{"op",Choice({"targets","open","read","close"})},{"target",Choice({"desktop","web"})},
                    {"system",Choice({"host","windows","linux","both"})},{"release_ref",object},
                    {"request_id",text},{"source_id",text},{"proposal",object},{"preview_id",text},{"steps",steps},
                    {"draft_id",text},{"expected_revision",text},{"world_key",text},{"original",flag},
                    {"transfer_id",text},{"offset",id}},{"op"})},
            play,
        }};
    }();
    return tools;
}

bool Player(const Caller& actor) {
    return actor && actor->subject.starts_with("player:");
}

// The platform workbench keeps its own service-profile contracts. In-session
// agents work with drafts, leaving publication and live-world control to the UI.
bool Visible(const Caller& actor, std::string_view name,bool proposals_only) {
    if (!actor || Player(actor)) return false;
    if (!proposals_only) return true;
    constexpr std::string_view writes[]{
        "worldloom_publish_world","worldloom_create_world","worldloom_create_world_branch","worldloom_authoring_release",
        "worldloom_register_provider_contract","worldloom_set_provider_contract",
        "worldloom_create_checkpoint","worldloom_restore_checkpoint","worldloom_set_world_execution",
        "worldloom_initialize_execution",
        "worldloom_request_world_advancement","worldloom_submit_action","worldloom_advance_action","worldloom_submit_connection_operation",
        "worldloom_submit_external_input","worldloom_submit_external_operation","worldloom_initialize_adoption_policy",
        "worldloom_set_world_connection","worldloom_set_external_connection","worldloom_recover_operation",
        "worldloom_propose_control_intent","worldloom_decide_control_intent",
        "worldloom_propose_adoption_policy","worldloom_confirm_adoption_policy","worldloom_adopt_change",
        "worldloom_review_change","worldloom_revoke_change_review"
    };
    return !name.starts_with("worldloom_apply_") &&
           std::find(std::begin(writes),std::end(writes),name)==std::end(writes);
}

void Filter(Value::Array& entries, const Caller& caller,const auto& allowed,bool proposals_only) {
    std::erase_if(entries,[&](const Value& item) {
        std::string name;
        if (!common_detail::ReadString(item,"name",name)) return true;
        if (!Visible(caller,name,proposals_only)) return true;
        if (name=="worldloom_list_model_tasks" || name=="worldloom_get_model_task")
            return !allowed("model_task:request") && !allowed("model_task:claim");
        if (name=="worldloom_claim_model_task" || name=="worldloom_submit_model_result")
            return !allowed("model_task:claim") || !allowed("model_task:submit");
        const auto* access=workbench_contract::Find(name);
        return access && !allowed(access->grant);
    });
}

void FilterProfiles(Value::Array& profiles,const Caller& caller,const auto& allowed,bool proposals_only) {
    if (!caller || Player(caller)) {
        profiles.clear();
        return;
    }
    for (auto& profile : profiles) {
        auto* fields = std::get_if<Value::Object>(&profile.data);
        if (!fields) continue;
        for (auto& [key,val] : *fields)
            if (key=="tools") if (auto* list = std::get_if<Value::Array>(&val.data)) Filter(*list,caller,allowed,proposals_only);
    }
}

Reply Reject(int status, std::string code, std::string error, Value details = {}) {
    Value::Object body{{"ok",Value(false)},{"status",DecI64(status)},{"code",Value(std::move(code))},
                       {"error",Value(std::move(error))}};
    if (!std::holds_alternative<std::monostate>(details.data)) body.emplace_back("details",std::move(details));
    return {Value(std::move(body)),true};
}

Reply Result(authoring::TrialResult result) {
    if (result.status==200) return {std::move(result.body),false};
    return Reject(result.status,std::move(result.code),std::move(result.error),std::move(result.body));
}


} // namespace

void WorldLoomHostApp::ServeAgentStream(std::istream& input, std::ostream& output, std::string_view credential) {
    const auto requested=config_.stdio_creation_role;
    if (credential.empty()) credential=BootstrapAgentToken();
    CommonPrincipalRef principal;
    const auto* role=creation::Find(requested);
    if (!role && wb_.Authorization().ResolvePrincipal(credential,principal)) role=PrincipalRole(principal);
    external::McpStdioTransport transport(role?creation_servers_.at(role->Endpoint())->bridge:mcp_bridge_);
    {
        std::lock_guard guard(programs_mutex_);
        accepting_programs_=true;
    }
    StartSimulation();
    try {
        (void)transport.ServeStream(input,output,std::cerr,credential);
    } catch (...) {
        DrainPrograms();
        StopSimulation();
        throw;
    }
    DrainPrograms();
    StopSimulation();
}

external::McpRequestTools WorldLoomHostApp::AgentMcpTools(const creation::Role* role) {
    const CommonScope project{CommonResourceRef{config_.authority,"project","studio"}};
    const auto granted = [this,project](const CommonPrincipalRef& actor, std::string_view action, std::string_view now) {
        return wb_.Authorization().HasActiveGrant(actor,action,project,now);
    };
    const auto editable = [this](const CommonPrincipalRef& actor,const HostedWorldSession& world) {
        return CanAccessHostedWorld(actor,world,"world:query") && CanAccessHostedWorld(actor,world,"draft:edit") &&
               CanAccessHostedWorld(actor,world,"world:preview");
    };

    const auto instance_editor=[this,editable](const CommonPrincipalRef& actor,std::string_view key={}) {
        std::lock_guard guard(worlds_mutex_);
        if (!key.empty()) {
            const auto found=worlds_.find(std::string(key));
            return found!=worlds_.end() && found->second.ActiveRuntime() && editable(actor,found->second);
        }
        return std::any_of(worlds_.begin(),worlds_.end(),[&](const auto& item) {
            return item.second.ActiveRuntime() && editable(actor,item.second);
        });
    };
    Tools hooks=PlayMcpTools();
    hooks.workbench=[this](const CommonPrincipalRef& actor,std::string_view name,const Value& args,
        std::string_view now,Tools::Cancellation cancel)->std::optional<CommonToolResult> {
        if (name=="worldloom_control_task" || name=="worldloom_evaluate_objective" || name=="worldloom_request_world_advancement")
            return ext_wb_.InvokeToolValue(name,args,actor,now,std::move(cancel));
        return HostedWorkbenchTool(actor,name,args,now,cancel.get());
    };
    hooks.cancellable=[](std::string_view name) {return name==kAgent || name==kRelease || name==kPlay || name==kDelivery || name==kCompose || name==kTrial || name=="worldloom_query_world" || name=="worldloom_preview_world" || name=="worldloom_control_task" || name=="worldloom_evaluate_objective" || name=="worldloom_request_world_advancement";};
    hooks.tool_revision=[this](const Caller& actor) {
        if (!actor) return std::string{};
        Value::Array permissions;
        for (const auto& grant:wb_.Authorization().AccessFor(*actor,CurrentIso8601Utc()).grants)
            permissions.emplace_back(Value::Array{Value(grant.action),grant.scope_filter.ToValue(),
                Value(grant.expires_at.value_or(""))});
        return Sha256::HashPrefixedHex(authoring_schema::Json(Value(std::move(permissions))));
    };
    hooks.studio_events=[this,editable,granted](const Caller& viewer,const Value& notice) {
        if (!viewer || Player(viewer)) return false;
        const auto topic=authoring_schema::Str(notice,"topic");
        const auto now=CurrentIso8601Utc();
        if (topic=="creation_parts_changed") return granted(*viewer,"draft:read",now) && granted(*viewer,"task:manage",now);
        const bool collaboration=topic.starts_with("offer_") || topic=="brief_changed";
        if (topic.starts_with("draft_") || topic=="release_published") return granted(*viewer,"draft:read",now);
        const auto* identity=Member(notice,"data");
        const auto key=identity?authoring_schema::Str(*identity,"world_key"):std::string{};
        if (key.empty() && collaboration)
            return granted(*viewer,"draft:edit",now) && granted(*viewer,"world:preview",now) && granted(*viewer,"task:manage",now);
        if (key.empty()) return topic!="trial_changed" && granted(*viewer,"world:query",now);
        std::lock_guard guard(worlds_mutex_);
        const auto at=worlds_.find(key);
        if (at==worlds_.end()) {
            if (topic=="trial_changed" || collaboration) return false;
            const auto stored=unloaded_.find(key);
            return stored!=unloaded_.end() && CanAccessHostedWorld(*viewer,stored->second,"runtime:read");
        }
        if (collaboration) return editable(*viewer,at->second) && CanAccessHostedWorld(*viewer,at->second,"task:manage");
        return topic=="trial_changed" ? editable(*viewer,at->second) :
            CanAccessHostedWorld(*viewer,at->second,"world:query");
    };
    hooks.visible_world=[this](const Caller& actor,std::string_view key) {
        if (!actor || key.empty()) return false;
        std::lock_guard guard(worlds_mutex_);
        const auto it=worlds_.find(std::string(key));
        return it!=worlds_.end() && CanAccessHostedWorld(*actor,it->second,"world:query");
    };
    hooks.author_events=[this](const Caller& actor,std::string_view key) {
        if (!actor || Player(actor)) return false;
        std::lock_guard guard(worlds_mutex_);
        const auto it=worlds_.find(std::string(key));
        return it!=worlds_.end() && CanAccessHostedWorld(*actor,it->second,"draft:edit") &&
            CanAccessHostedWorld(*actor,it->second,"world:query");
    };
    const auto releases=[this]{
        Value::Array rows;
        for (const auto& release:wb_.Releases()) rows.push_back(release.ToValue());
        return Value(std::move(rows));
    };
    const auto jobs=[this,project](const CommonPrincipalRef& viewer,std::string_view wanted,
            std::vector<Tools::Resource>* catalog)->std::optional<Value> {
        const auto now=CurrentIso8601Utc();
        std::vector<CommonScope> scopes{project};
        std::set<std::string> linked;
        std::map<std::string,std::string> boundaries;
        const auto assigned=ext_wb_.AssignedTaskScopes(viewer,now);
        {
            std::lock_guard guard(worlds_mutex_);
            for (const auto& [key,world]:worlds_) {
                if (!world.ActiveRuntime()) continue;
                const bool query=CanAccessHostedWorld(viewer,world,"world:query");
                if (query && !world.connections.empty()) linked.insert(key);
                if (query && catalog) {
                    const auto* active=world.ActiveRuntime();
                    std::string stamp=std::to_string(active->GetRevision())+"/"+std::to_string(active->GetWorldTime());
                    for (const auto& [seat,role]:world.play_seats) if (seat.first==viewer.subject)
                        stamp+=(seat.second?"/agent/":"/player/")+role;
                    boundaries.emplace(key,std::move(stamp));
                }
                if (!query && !CanAccessHostedWorld(viewer,world,"operation:read")) continue;
                auto& scope=scopes.emplace_back(project);
                scope.world=CommonResourceRef{config_.authority,"world",world.world_id};
                scope.instance=CommonResourceRef{config_.authority,"instance",key};
                scope.branch=CommonResourceRef{config_.authority,"branch",world.branch_id};
            }
        }
        for (const auto& scope:assigned)
            if (std::find(scopes.begin(),scopes.end(),scope)==scopes.end()) scopes.push_back(scope);
        for (const auto& area:scopes) {
            const auto allowed=[&](std::string_view action){return wb_.Authorization().HasActiveGrant(viewer,action,area,now);};
            CommonRequestContext context;
            context.scope=area;
            context.service_profile=wb_.ScalarProfileRef();
            context.purpose="read_task";
            const auto execute=[&](const std::string& tool,Value::Object input) {
                const Value config(Value::Object{{"contract_version",Value("1")},{"context",context.ToValue()},
                    {"input",Value(std::move(input))}});
                return ext_wb_.InvokeToolValue(tool,config,viewer,now);
            };
            const auto contract_scope=area.instance?area.instance->id:area.project.id;
            for (const bool provider:{false,true}) {
                if (provider?!allowed("capability:list"):!allowed("extension:develop")) continue;
                const auto resource=provider?"provider":"extension";
                if (!catalog && !wanted.starts_with(Reference(resource,contract_scope)+"/")) continue;
                std::string token;
                do {
                    Value::Object filters{{"limit",DecI64(128)}};
                    if (!token.empty()) filters.emplace_back("cursor",Value(token));
                    auto page=execute(provider?"worldloom_list_provider_contracts":"worldloom_list_extensions",std::move(filters));
                    if (!page.data || page.error) break;
                    const auto* data=Member(page.data->value,"items");
                    const auto* items=data?std::get_if<Value::Array>(&data->data):nullptr;
                    if (!items) break;
                    for (const auto& entry:*items) {
                        CommonResourceRef ref;
                        CommonVersionRef model;
                        if (provider?!common_detail::ReadStruct(entry,"model_ref",model):
                                     !common_detail::ReadStruct(entry,"task_ref",ref)) continue;
                        const auto uri=WorldResource(resource,contract_scope,provider?model.content_id:ref.id);
                        if (catalog) {
                            const auto caption=authoring_schema::Str(entry,"capability_id")+" · "+
                                (provider?model.version:authoring_schema::Str(entry,"status"));
                            catalog->push_back({uri,caption,provider?"提供者的输入输出约定、版本与当前可用范围":
                                "扩展源码、输入端口、模型依赖和制品状态",Sha256::HashPrefixedHex(authoring_schema::Json(entry))});
                        } else if (wanted==uri) {
                            if (provider) return entry;
                            auto detail=execute("worldloom_get_extension",{{"extension_task",ref.ToValue()}});
                            if (detail.data && !detail.error) return std::move(detail.data->value);
                            return {};
                        }
                    }
                    const auto next=authoring_schema::Str(page.data->value,"next_cursor");
                    if (next==token) break;
                    token=next;
                } while (!token.empty());
            }
            if (!catalog && (wanted.starts_with("worldloom://extension/") || wanted.starts_with("worldloom://provider/"))) continue;
            if (area.instance && allowed("world:query") &&
                (catalog || wanted.starts_with(Reference("objective",area.instance->id)+"/") ||
                 wanted.starts_with(Reference("evaluation",area.instance->id)+"/") ||
                 wanted.starts_with(Reference("active-objective",area.instance->id)+"/"))) {
                std::string cursor;
                do {
                    Value::Object filters{{"limit",DecI64(128)}};
                    if (!cursor.empty()) filters.emplace_back("cursor",Value(cursor));
                    const auto page=execute("worldloom_list_objectives",std::move(filters));
                    if (!page.data || page.error) break;
                    const auto* items=Member(page.data->value,"items");
                    const auto* list=items?std::get_if<Value::Array>(&items->data):nullptr;
                    if (!list) break;
                    for (const auto& row:*list) {
                        CommonVersionRef version;
                        if (!common_detail::ReadStruct(row,"objective",version)) continue;
                        const auto uri=WorldResource("objective",area.instance->id,version.content_id);
                        CommonResourceRef adoption;
                        const bool active=Member(row,"active") && *Member(row,"active")==Value(true);
                        (void)common_detail::ReadStruct(row,"activation",adoption);
                        const auto revision=Sha256::HashPrefixedHex(version.content_id+"|"+adoption.id);
                        const auto title=authoring_schema::Str(row,"title")+" · "+version.version;
                        if (catalog)
                            catalog->push_back({uri,title,area.instance->id+" 的目标条件与观察范围",revision});
                        else if (wanted==uri) {
                            auto result=execute("worldloom_get_objective",{{"objective",version.ToValue()}});
                            if (result.data && !result.error) return std::move(result.data->value);
                            return {};
                        }
                        if (!active) continue;
                        const auto current=WorldResource("active-objective",area.instance->id,version.resource.id);
                        const auto value=WorldResource("evaluation",area.instance->id,version.resource.id);
                        if (catalog) {
                            catalog->push_back({current,"当前目标 · "+title,"当前采用的版本与判据",revision});
                            const auto at=boundaries.find(area.instance->id);
                            if (at!=boundaries.end())
                                catalog->push_back({value,"目标评价 · "+title,"按当前授权视角读取实例的实际达标情况",
                                    Sha256::HashPrefixedHex(revision+"|"+at->second)});
                        } else if (wanted==current || wanted==value) {
                            auto result=execute(wanted==current?"worldloom_get_objective":"worldloom_evaluate_objective",
                                                {{"active_id",Value(version.resource.id)}});
                            if (result.data && !result.error) return std::move(result.data->value);
                            return {};
                        }
                    }
                    const auto next=authoring_schema::Str(page.data->value,"next_cursor");
                    if (next==cursor) break;
                    cursor=next;
                } while (!cursor.empty());
            }
            if (!catalog && (wanted.starts_with("worldloom://objective/") || wanted.starts_with("worldloom://active-objective/") ||
                wanted.starts_with("worldloom://evaluation/"))) continue;
            if (area.instance && linked.contains(area.instance->id) &&
                (catalog || wanted.starts_with(Reference("connection",area.instance->id)+"/"))) {
                for (bool external_system:{false,true}) {
                    std::string page_key;
                    do {
                        Value::Object filters{{"limit",DecI64(128)}};
                        if (!page_key.empty()) filters.emplace_back("cursor",Value(page_key));
                        const auto reply=execute(external_system?"worldloom_list_external_connections":"worldloom_list_world_connections",
                                                 std::move(filters));
                        if (reply.error || !reply.data) break;
                        const auto* raw=Member(reply.data->value,"items");
                        const auto* rows=raw?std::get_if<Value::Array>(&raw->data):nullptr;
                        if (!rows) break;
                        for (const auto& row:*rows) {
                            const auto id=authoring_schema::Str(row,"connection_id");
                            const auto uri=WorldResource("connection",area.instance->id,id);
                            if (catalog) {
                                catalog->push_back({uri,area.instance->id+" · "+id,
                                    "世界连接、可用状态和有权读取的操作回执",
                                    Sha256::HashPrefixedHex(authoring_schema::Json(row))});
                            } else if (wanted==uri) {
                                Value::Object answer{{"connection",row}};
                                if (allowed("operation:read")) {
                                    auto recent=execute("worldloom_list_connection_operations",
                                        {{"connection_id",Value(id)},{"limit",DecI64(32)}});
                                    if (recent.data && !recent.error) answer.emplace_back("operations",std::move(recent.data->value));
                                }
                                return Value(std::move(answer));
                            }
                        }
                        const auto next=authoring_schema::Str(reply.data->value,"next_cursor");
                        if (next==page_key) break;
                        page_key=next;
                    } while (!page_key.empty());
                }
            }
            if (!catalog && wanted.starts_with("worldloom://connection/")) continue;
            for (const bool compute:{false,true}) {
                if (compute ? !(allowed("model_task:claim") || allowed("model_task:request")) :
                    !allowed("operation:read")) continue;
                std::string cursor;
                do {
                    Value::Object filters{{"limit",DecI64(128)}};
                    if (!cursor.empty()) filters.emplace_back("cursor",Value(cursor));
                    auto page=execute(compute?"worldloom_list_model_tasks":"worldloom_list_tasks",std::move(filters));
                    if (!page.data || page.error) break;
                    const auto* items=Member(page.data->value,compute?"items":"tasks");
                    const auto* entries=items?std::get_if<Value::Array>(&items->data):nullptr;
                    if (!entries) break;
                    for (const auto& item:*entries) {
                        CommonResourceRef ref;
                        if (!common_detail::ReadStruct(item,"task_ref",ref)) continue;
                        if (catalog && !compute && Member(item,"offer") && allowed("task:manage") &&
                            allowed("draft:edit") && allowed("world:preview")) {
                            auto receipt=*Member(item,"offer");
                            const auto ticket=authoring_schema::Str(receipt,"offer_id");
                            const auto* origin=Member(receipt,"source");
                            if (origin && !ticket.empty() && (!Member(*origin,"draft_id") || allowed("draft:read")) &&
                                (!Member(*origin,"world_key") || (area.instance && area.instance->id==authoring_schema::Str(*origin,"world_key") &&
                                 boundaries.contains(area.instance->id)))) {
                                if (auto where=OfferDelivery(viewer,*origin,ticket,authoring_schema::Str(receipt,"plan_id")))
                                    std::get<Value::Object>(receipt.data).emplace_back("delivery",std::move(*where));
                                catalog->push_back({Reference("offer",ticket),authoring_schema::Str(item,"title"),
                                    "提议决定、批次去向和反馈",Sha256::HashPrefixedHex(authoring_schema::Json(receipt))});
                            }
                        }
                        if (!compute && Member(item,"outputs")) {
                            const auto* outputs=std::get_if<Value::Array>(&Member(item,"outputs")->data);
                            if (outputs) for (const auto& value:*outputs) {
                                const auto* name=std::get_if<std::string>(&value.data);
                                if (!name) continue;
                                const auto path=WorldResource("output",ref.id,*name);
                                if (catalog) catalog->push_back({path,authoring_schema::Str(item,"title")+" · "+*name,
                                    "已满足任务约定的交付物及其来源",
                                    authoring_schema::Str(item,"completion_id")+"/"+authoring_schema::Str(item,"plan_revision")});
                                else if (wanted==path) {
                                    auto result=execute("worldloom_get_task",{{"task",ref.ToValue()},{"output",value},
                                        {"completion_id",*Member(item,"completion_id")},
                                        {"expected_plan_revision",*Member(item,"plan_revision")}});
                                    if (result.data && !result.error) return std::move(result.data->value);
                                    return {};
                                }
                            }
                        }
                        const auto uri=Reference(compute?"model-task":"task",ref.id);
                        if (catalog) {
                            const auto title=authoring_schema::Str(item,compute?"capability_id":"title");
                            const auto phase=authoring_schema::Str(item,compute?"status":"state");
                            catalog->push_back({uri,title+" · "+phase,
                                compute?"计算任务状态与获准读取的结果":"创作计划、步骤、判据与作者决定",
                                Sha256::HashPrefixedHex(authoring_schema::Json(item))});
                        } else if (wanted==uri) {
                            auto result=execute(compute?"worldloom_get_model_task":"worldloom_get_task",
                                {{compute?"model_task":"task",ref.ToValue()}});
                            if (result.data && !result.error) return std::move(result.data->value);
                            return {};
                        }
                    }
                    const auto next=authoring_schema::Str(page.data->value,"next_cursor");
                    if (next==cursor) break;
                    cursor=next;
                } while (!cursor.empty());
            }
        }
        return {};
    };
    hooks.resources=[this,role,editable,granted,instance_editor,releases,jobs,play=hooks.resources](const Caller& actor) {
        if (Player(actor)) return play(actor);
        std::vector<Tools::Resource> entries;
        if (!actor) return entries;
        if (!role || role->Director() || role->id=="modeling" || role->tools.contains("list_objectives")) (void)jobs(*actor,{},&entries);
        const auto now=CurrentIso8601Utc();
        const bool project_creation=granted(*actor,"draft:edit",now) && granted(*actor,"world:preview",now);
        const bool create=project_creation || instance_editor(*actor);
        const bool read=granted(*actor,"draft:read",now);
        std::string version;
        if (read) {
            const auto projects=ProjectList();
            entries.push_back({"worldloom://studio/releases","发行版","作品修订、依赖版本及发行标识",
                Sha256::HashPrefixedHex(authoring_schema::Json(releases()))});
            version=authoring_schema::Json(projects);
            entries.push_back({"worldloom://studio/projects","作品","可读取的作品及当前修订",Sha256::HashPrefixedHex(version)});
            if (project_creation && (!role || role->Director())) for (const auto& project:std::get<Value::Array>(projects.data)) {
                CommonSnapshotRef snapshot;
                if (!common_detail::ReadStruct(project,"draft",snapshot)) continue;
                entries.push_back({Reference("draft",snapshot.resource.id),authoring_schema::Str(project,"title"),
                    "作品当前修订的可编辑定义",snapshot.revision});
            }
        }
        if (granted(*actor,"capability:list",now)) {
            entries.push_back({"worldloom://studio/models","计算模型接口","已登记制品、输入端口和精确依赖",
                Sha256::HashPrefixedHex(authoring_schema::Json(ext_wb_.RegisteredInterfaces()))});
        }
        if (create) {
            if (read && granted(*actor,"capability:list",now))
                for (const auto& ext:ext_wb_.RegisteredModelSources()) version+=ext.built_artifact_content_id;
            if (granted(*actor,"definition:read",now)) {
                const auto classes=ext_wb_.ClassVersions();
                const auto identity=Sha256::HashPrefixedHex(authoring_schema::Json(classes));
                version+=identity;
                entries.push_back({"worldloom://studio/classes","对象类型","类型版本、继承关系和有效属性",identity});
            }
            entries.push_back({"worldloom://studio/catalog","创作能力","世界包、计算模型、提案及任务契约",Sha256::HashPrefixedHex(version)});
            std::string cursor;
            do {
                Value::Object page{{"op",Value("briefs")},{"limit",DecI64(128)}};
                if (!cursor.empty()) page.emplace_back("cursor",Value(cursor));
                const auto replies=AuthoringAgent(*actor,Value(std::move(page)));
                if (replies.status!=200) break;
                const auto* data=Member(replies.body,"briefs");
                const auto* rows=data?std::get_if<Value::Array>(&data->data):nullptr;
                if (!rows) break;
                for (const auto& item:*rows) {
                    const auto ticket=authoring_schema::Str(item,"brief_id");
                    entries.push_back({Reference("brief",ticket),authoring_schema::Str(item,"title"),
                        "创作要求、作者选区、作品修订和当前对话",authoring_schema::Str(item,"revision")});
                }
                const auto next=authoring_schema::Str(replies.body,"next_cursor");
                if (next==cursor) break;
                cursor=next;
            } while (!cursor.empty());
            if (!role || role->Director()) {
            const auto inbox=AuthoringAgent(*actor,Value(Value::Object{{"op",Value("list")}}));
            if (inbox.status==200) entries.push_back({"worldloom://studio/offers","创作提议","可接手的提议与任务",
                Sha256::HashPrefixedHex(authoring_schema::Json(inbox.body))});
            }
        }
        std::lock_guard guard(worlds_mutex_);
        for (const auto& [key,session]:worlds_) {
            if (!session.ActiveRuntime() || !CanAccessHostedWorld(*actor,session,"world:query")) continue;
            auto revision=std::to_string(session.ActiveRuntime()->GetRevision());
            if (session.subsystems) for (const auto& [id,owner]:session.subscription_owners) {
                if (owner!=actor->subject) continue;
                const auto& sub=*session.subsystems;
                const auto at=sub.cursors_meta.find(id);
                if (at==sub.cursors_meta.end()) continue;
                const auto& cursor=at->second;
                if (!cursor.app_binding_id.empty() && (!CanAccessHostedWorld(*actor,session,"binding:read") ||
                    !session.ApplicationFor(cursor.app_binding_id,*actor))) continue;
                entries.push_back({WorldResource("subscription",key,id),session.title+" · "+id,
                    "应用的未确认投递和断点，处理后通过 ack_subscription 明确确认",
                    revision+"/"+std::to_string(sub.delivery.NextPosition())+"/"+
                    std::to_string(cursor.continuous_ack_pos)+"/"+std::to_string(cursor.transport_acked_pos)+"/"+
                    std::to_string(cursor.playback_acked_pos)});
            }
            if (CanAccessHostedWorld(*actor,session,"draft:edit")) {
                Value::Array boundaries;
                for (const auto& ck:session.checkpoints) boundaries.emplace_back(Value::Array{
                    Value(ck.checkpoint_id),Value(ck.content_sha256),Value(std::to_string(ck.storage_revision))});
                entries.push_back({Reference("checkpoints",key),session.title+" · 存档","当前分支可读取的历史边界",
                    Sha256::HashPrefixedHex(authoring_schema::Json(Value(std::move(boundaries))))});
            }
            if (session.subsystems) {
                const auto& service=session.subsystems->control_handoff;
                const bool manager=CanAccessHostedWorld(*actor,session,"control:manage");
                for (const auto& [subject,binding]:service.Bindings()) {
                    if (!manager && binding.controller_id!=actor->subject && !binding.CanPropose(actor->subject)) continue;
                    std::string stamp=revision+"/"+std::to_string(binding.revision);
                    for (const auto& proposal:service.Intents(subject,session.ActiveRuntime()->GetRevision()))
                        if (manager || binding.controller_id==actor->subject || proposal.source==actor->subject)
                            stamp+="/"+proposal.id;
                    entries.push_back({Reference("control",key)+"/"+subject,session.title+" · 对象 #"+subject,
                        "控制绑定、待决定意图和当前身份的操作范围",Sha256::HashPrefixedHex(stamp)});
                }
            }
            if (!editable(*actor,session)) continue;
            const auto trial=trials_.find(key);
            if (trial!=trials_.end() && trial->second && trial->second->scene && trial->second->scene->ActiveRuntime())
                revision+="/"+trial->second->revision+"/"+std::to_string(trial->second->scene->ActiveRuntime()->GetRevision());
            entries.push_back({Reference("trial",key),session.title,"试运行状态、草稿修订与明确编辑",revision});
        }
        return entries;
    };
    hooks.lookup=[this](const Caller& actor,std::string_view uri,std::optional<Tools::Resource>& entry) {
        constexpr std::string_view prefix="worldloom://offer/";
        if (!uri.starts_with(prefix)) return false;
        entry.reset();
        if (!actor || Player(actor)) return true;
        const auto ticket=std::string(uri.substr(prefix.size()));
        if (ticket.empty() || ticket.size()>128) return true;
        const auto response=AuthoringAgent(*actor,Value(Value::Object{{"op",Value("offer_receipt")},{"offer_id",Value(ticket)}}));
        const auto* receipt=Member(response.body,"receipt");
        if (response.status==200 && receipt)
            entry=Tools::Resource{std::string(uri),ticket,"提议决定、批次去向和反馈",Sha256::HashPrefixedHex(authoring_schema::Json(*receipt))};
        return true;
    };
    hooks.read=[this,role,granted,instance_editor,releases,project,jobs,play=hooks.read](const Caller& actor,std::string_view uri)->std::optional<Value> {
        if (Player(actor)) return play(actor,uri);
        if (!actor) return {};
        const auto now=CurrentIso8601Utc();
        const auto read=granted(*actor,"draft:read",now);
        if (uri.starts_with("worldloom://task/") || uri.starts_with("worldloom://model-task/") ||
            uri.starts_with("worldloom://connection/") || uri.starts_with("worldloom://objective/") ||
            uri.starts_with("worldloom://evaluation/") || uri.starts_with("worldloom://active-objective/") ||
            uri.starts_with("worldloom://extension/") || uri.starts_with("worldloom://provider/") ||
            uri.starts_with("worldloom://output/"))
            return jobs(*actor,uri,nullptr);
        if (uri=="worldloom://studio/models" && granted(*actor,"capability:list",now)) return ext_wb_.RegisteredInterfaces();
        if (uri=="worldloom://studio/classes" && granted(*actor,"definition:read",now)) return ext_wb_.ClassVersions();
        if (uri=="worldloom://studio/projects" && read) return ProjectList();
        if (uri=="worldloom://studio/releases" && read) return releases();
        if (uri.starts_with("worldloom://control/") || uri.starts_with("worldloom://checkpoints/")) {
            CommonRequestContext context;
            context.scope=project;
            context.service_profile=wb_.ScalarProfileRef();
            context.purpose="read_boundary";
            std::string subject;
            {
                std::lock_guard guard(worlds_mutex_);
                for (const auto& [key,session]:worlds_) {
                    if (!session.ActiveRuntime() || !CanAccessHostedWorld(*actor,session,"world:query")) continue;
                    const auto prefix=Reference("control",key)+"/";
                    if (uri.starts_with(prefix)) {
                        subject=uri.substr(prefix.size());
                        if (subject.empty()) return {};
                    } else if (Reference("checkpoints",key)!=uri) continue;
                    context.scope.world=CommonResourceRef{config_.authority,"world",session.world_id};
                    context.scope.instance=CommonResourceRef{config_.authority,"instance",key};
                    context.scope.branch=CommonResourceRef{config_.authority,"branch",session.branch_id};
                    break;
                }
            }
            if (!context.scope.world) return {};
            if (!subject.empty()) {
                auto result=AccessOperation("worldloom_list_control_intents",context,*actor,
                    Value(Value::Object{{"actor_id",Value(subject)}}));
                if (result.data && !result.error) return std::move(result.data->value);
                return {};
            }
            const CommonSnapshotRef world{*context.scope.world,"0"};
            const CommonTypedValue view{wb_.SchemaRefFor("Identifier"),Value("author")};
            const CommonTypedValue query{wb_.SchemaRefFor("TypedValue"),Value(Value::Object{{"op",Value("checkpoints")}})};
            const Value args(Value::Object{{"contract_version",Value("1")},{"context",context.ToValue()},
                {"input",Value(Value::Object{{"world",world.ToValue()},{"view",view.ToValue()},{"query",query.ToValue()}})}});
            auto result=HostedWorkbenchTool(*actor,"worldloom_query_world",args,now);
            if (result && result->data && !result->error) return std::move(result->data->value);
            return {};
        }
        if (uri.starts_with("worldloom://subscription/")) {
            CommonRequestContext context;
            context.scope=project;
            context.service_profile=wb_.ScalarProfileRef();
            context.purpose="subscription";
            std::string subscription;
            {
                std::lock_guard guard(worlds_mutex_);
                for (const auto& [key,session]:worlds_) {
                    if (!session.ActiveRuntime() || !CanAccessHostedWorld(*actor,session,"world:query")) continue;
                    for (const auto& [id,owner]:session.subscription_owners) {
                        if (owner!=actor->subject || WorldResource("subscription",key,id)!=uri) continue;
                        context.scope.world=CommonResourceRef{config_.authority,"world",session.world_id};
                        context.scope.instance=CommonResourceRef{config_.authority,"instance",key};
                        context.scope.branch=CommonResourceRef{config_.authority,"branch",session.branch_id};
                        subscription=id;
                        break;
                    }
                    if (!subscription.empty()) break;
                }
            }
            if (subscription.empty()) return {};
            auto response=AccessOperation("worldloom_read_subscription",context,*actor,
                Value(Value::Object{{"subscription_id",Value(subscription)}}));
            if (!response.data) return {};
            return std::move(response.data->value);
        }
        if (uri.starts_with("worldloom://trial/")) {
            std::string key;
            {
                std::lock_guard guard(worlds_mutex_);
                for (const auto& [name,_]:worlds_) if (Reference("trial",name)==uri) {key=name;break;}
            }
            if (key.empty()) return {};
            auto trial=HandleTrial(*actor,Value(Value::Object{{"op",Value("open")},{"world_key",Value(key)},
                {"view",Value(Value::Object{{"objects",Value(Value::Object{{"limit",DecI64(384)}})}})}}));
            if (trial.status==200) return std::move(trial.body);
            return {};
        }
        const bool project_creation=granted(*actor,"draft:edit",now) && granted(*actor,"world:preview",now);
        if (!project_creation && !instance_editor(*actor)) return {};
        if (uri=="worldloom://studio/catalog") {
            auto catalog=CreationCatalog(*actor,role,Value(Value::Object{}));
            if (catalog.status==200) return std::move(catalog.body);
            return {};
        }
        constexpr std::string_view offer_prefix="worldloom://offer/";
        if (uri.starts_with(offer_prefix)) {
            auto value=AuthoringAgent(*actor,Value(Value::Object{{"op",Value("offer_receipt")},
                {"offer_id",Value(std::string(uri.substr(offer_prefix.size())))}}));
            if (value.status==200) return std::move(value.body);
            return {};
        }
        constexpr std::string_view brief_prefix="worldloom://brief/";
        if (uri.starts_with(brief_prefix)) {
            auto value=AuthoringAgent(*actor,Value(Value::Object{{"op",Value("read_brief")},
                {"brief_id",Value(std::string(uri.substr(brief_prefix.size())))}}));
            if (value.status==200) return std::move(value.body);
            return {};
        }
        if (uri=="worldloom://studio/offers") {
            auto offers=AuthoringAgent(*actor,Value(Value::Object{{"op",Value("list")}}));
            if (offers.status==200) return std::move(offers.body);
        }
        if (project_creation && read && uri.starts_with("worldloom://draft/")) {
            const auto projects=ProjectList();
            for (const auto& project:std::get<Value::Array>(projects.data)) {
                CommonSnapshotRef snapshot;
                if (!common_detail::ReadStruct(project,"draft",snapshot) || Reference("draft",snapshot.resource.id)!=uri) continue;
                auto source=ResolveGameSource(*actor,Value(Value::Object{{"draft_id",Value(snapshot.resource.id)},
                    {"expected_revision",Value(snapshot.revision)}}));
                if (source.status!=200) return {};
                return Value(Value::Object{{"draft",snapshot.ToValue()},{"definition",std::move(source.body)}});
            }
        }
        return {};
    };
    hooks.discover = [this,role,granted,editable,project](const Caller& caller, Value::Object& body, std::string_view now) {
        const bool proposals_only=caller && wb_.Authorization().ProposalsOnly(*caller);
        const auto access=caller ? wb_.Authorization().AccessFor(*caller,now) : AuthorizationService::AccessSnapshot{};
        const auto allowed=[&](std::string_view permission) {
            return std::any_of(access.grants.begin(),access.grants.end(),[&](const auto& grant) {
                const auto& resource=grant.scope_filter.project;
                return resource.authority==config_.authority && (resource.id=="studio" || resource.id=="*") &&
                    (grant.action==permission || grant.action=="*");
            });
        };
        if (caller && !Player(caller)) {
            Value::Array permissions;
            for (const auto& grant:access.grants) {
                if (grant.scope_filter.project.authority!=config_.authority ||
                    (grant.scope_filter.project.id!="studio" && grant.scope_filter.project.id!="*")) continue;
                Value::Object permission{{"action",Value(grant.action)},{"scope",grant.scope_filter.ToValue()}};
                if (grant.expires_at) permission.emplace_back("expires_at",Value(*grant.expires_at));
                permissions.emplace_back(std::move(permission));
            }
            body.emplace_back("worldloomEvents",Value(Value::Array{Value("notifications/worldloom/studio"),
                Value("notifications/world/event"),Value("notifications/operation/updated"),Value("notifications/progress"),
                Value("notifications/resources/updated"),Value("notifications/resources/list_changed"),
                Value("notifications/tools/list_changed"),Value("notifications/prompts/list_changed")}));
            body.emplace_back("worldloomAccess",Value(Value::Object{{"permissions",Value(std::move(permissions))},
                {"revision",Value(std::to_string(access.revision))},{"proposals_only",Value(proposals_only)}}));
            Value::Array scopes,stored;
            scopes.emplace_back(Value::Object{{"title",Value("创作工作台")},{"scope",project.ToValue()}});
            {
                std::lock_guard guard(worlds_mutex_);
                for (const auto& [key,session]:worlds_) {
                    if (!session.ActiveRuntime() || !CanAccessHostedWorld(*caller,session,"world:query")) continue;
                    const auto at=key.rfind('@');
                    if (at==std::string::npos) continue;
                    auto scope=project;
                    scope.world=CommonResourceRef{config_.authority,"world",key.substr(0,at)};
                    scope.instance=CommonResourceRef{config_.authority,"instance",key};
                    scope.branch=CommonResourceRef{config_.authority,"branch",key.substr(at+1)};
                    scopes.emplace_back(Value::Object{{"title",Value(session.title)},{"world_key",Value(key)},
                        {"stage",Value(session.Stage())},{"scope",scope.ToValue()},
                        {"execution_profile",session.ActiveRuntime()->GetProfile()==kernel::WorldRuntimeProfile::RELATIONS?
                            wb_.RelationsExecutionProfileRef().ToValue():wb_.DefaultExecutionProfileRef().ToValue()},
                        {"storage_profile",wb_.DefaultStorageProfileRef().ToValue()},
                        {"revision",Value(FormatRevisionU64(session.ActiveRuntime()->GetRevision()))},
                        {"author",Value(CanAccessHostedWorld(*caller,session,"draft:edit"))}});
                }
                for (const auto& [key,session]:unloaded_) {
                    if (!session.stored || !CanAccessHostedWorld(*caller,session,"runtime:read")) continue;
                    auto scope=project;
                    scope.world=CommonResourceRef{config_.authority,"world",session.world_id};
                    scope.instance=CommonResourceRef{config_.authority,"instance",key};
                    scope.branch=CommonResourceRef{config_.authority,"branch",session.branch_id};
                    stored.emplace_back(Value::Object{{"title",Value(session.title)},{"world_key",Value(key)},
                        {"scope",scope.ToValue()},{"stage",Value(session.Stage())},
                        {"revision",Value(FormatRevisionU64(session.stored->revision))}});
                }
            }
            Value::Array assignments;
            for (const auto& area:ext_wb_.AssignedTaskScopes(*caller,now)) {
                if (!area.instance || area.project!=project.project) continue;
                assignments.emplace_back(Value::Object{{"scope",area.ToValue()},{"world_key",Value(area.instance->id)},
                    {"title",Value("计算任务")},{"task_only",Value(true)}});
            }
            body.emplace_back("worldloomAssignedScopes",Value(std::move(assignments)));
            body.emplace_back("worldloomScopes",Value(std::move(scopes)));
            body.emplace_back("worldloomStoredInstances",Value(std::move(stored)));
            if (allowed("task:manage")) {
                Value::Array program,input_reviews;
                for (const auto name:package::TaskProgram::tools) {
                    const auto* contract=workbench_contract::Find(name);
                    if (Visible(caller,name,proposals_only) && (name==kRelease ? (allowed("world:publish") || allowed("world:create")) : name=="worldloom_get_model_task" ? (allowed("model_task:claim") || allowed("model_task:request")) : contract ? allowed(contract->grant) :
                        (allowed("draft:edit") && allowed("world:preview")))) {
                        program.emplace_back(std::string(name));
                        if (package::TaskProgram::AuthorDecision(name)) input_reviews.emplace_back(std::string(name));
                    }
                }
                body.emplace_back("worldloomTaskTools",Value(std::move(program)));
                body.emplace_back("worldloomTaskInputReviews",Value(std::move(input_reviews)));
            }
            body.emplace_back("worldloomSchemas",Value(Value::Object{
                {"identifier",wb_.SchemaRefFor("Identifier").ToValue()},
                {"value",wb_.SchemaRefFor("TypedValue").ToValue()}}));
        }
        for (auto& [key,val] : body) {
            auto* rows = std::get_if<Value::Array>(&val.data);
            if (!rows) continue;
            if (key=="serviceProfiles") FilterProfiles(*rows,caller,allowed,proposals_only);
            if (key!="tools") continue;
            Filter(*rows,caller,allowed,proposals_only);
            if (role) std::erase_if(*rows,[&](const auto& item){return !role->Allows(authoring_schema::Str(item,"name"));});
            // Describe the existing workbench envelope without changing the
            // profile's versioned schema or its validation on invocation.
            const auto envelope = Object({{"contract_version",Choice({"1"})},
                {"context",Type("object")},{"input",Type("object")}},{"contract_version","context","input"});
            for (auto& row : *rows) {
                auto* fields = std::get_if<Value::Object>(&row.data);
                if (!fields) continue;
                const auto* method=workbench_contract::Find(authoring_schema::Str(row,"name"));
                if (method) {
                    fields->emplace_back("description",Value(method->description));
                    if (method->name=="list_model_tasks" || method->name=="get_model_task")
                        fields->emplace_back("anyPermission",Value(Value::Array{Value("model_task:request"),Value("model_task:claim")}));
                    else if (method->name=="claim_model_task" || method->name=="submit_model_result")
                        fields->emplace_back("allPermissions",Value(Value::Array{Value("model_task:claim"),Value("model_task:submit")}));
                    else fields->emplace_back("requiredPermission",Value(std::string(method->grant)));
                }
                if (!Member(row,"inputSchema"))
                    fields->emplace_back("inputSchema",method ? workbench_contract::Arguments(*method) : envelope);
                if (!Member(row,"outputSchema")) fields->emplace_back("outputSchema",method ? workbench_contract::Output(*method) : Type("object"));
            }
            if (!caller) continue;
            const bool player = Player(caller);
            const bool create = !player && granted(*caller,"draft:edit",now) && granted(*caller,"world:preview",now);
            bool trial = create;
            if (!player && !trial) {
                std::lock_guard guard(worlds_mutex_);
                trial = std::any_of(worlds_.begin(),worlds_.end(),[&](const auto& entry) {
                    return editable(*caller,entry.second);
                });
            }
            for (const auto& tool : SessionTools()) {
                const bool available = tool.name==kPlay ? player && granted(*caller,"world:query",now) &&
                    granted(*caller,"world:interact",now) :
                    (tool.name==kTrial || tool.name==kAgent || tool.name==kCatalog || tool.name==kCompose) ? trial :
                    tool.name==kRelease ? !player && !wb_.Authorization().ProposalsOnly(*caller) &&
                        (granted(*caller,"world:publish",now) || granted(*caller,"world:create",now)) :
                    tool.name==kDelivery ? create && !wb_.Authorization().ProposalsOnly(*caller) &&
                        granted(*caller,"world:publish",now) : create;
                if (available && (!role || role->Allows(tool.name))) rows->push_back(
                    tool.name==kPlay?PlayTool(PlayerServices(*caller)).Descriptor():tool.Descriptor());
            }
        }
    };
    hooks.call = [this,role,granted,instance_editor,play=hooks.call](const Caller& caller,std::string_view name,const Value& args,
                     std::string_view now,Tools::Cancellation cancellation) -> std::optional<Reply> {
        total_mcp_calls_.fetch_add(1,std::memory_order_relaxed);
        const auto& tools = SessionTools();
        const auto found = std::find_if(tools.begin(),tools.end(),[&](const Tool& tool) { return tool.name==name; });
        if (found==tools.end()) {
            const bool proposals_only=caller && wb_.Authorization().ProposalsOnly(*caller);
            if (Visible(caller,name,proposals_only)) {
                CommonRequestContext context;
                if (common_detail::ReadStruct(args,"context",context) && context.scope.application_binding) {
                    const auto& scope=context.scope;
                    const auto& ref=*scope.application_binding;
                    if (!scope.world || !scope.instance || !scope.branch || ref.kind!="application_binding" ||
                        ref.authority!=config_.authority) return Reject(403,"forbidden","请指定完整的应用绑定范围");
                    const auto key=ScopedWorldKey(config_.authority,*scope.world,scope);
                    std::lock_guard lock(worlds_mutex_);
                    if (!key || !worlds_.contains(*key) || !worlds_.at(*key).ApplicationFor(ref.id,*caller) ||
                        !CanAccessHostedWorld(*caller,worlds_.at(*key),"binding:read"))
                        return Reject(403,"forbidden","应用绑定未开启或不属于当前身份");
                }
                return std::nullopt;
            }
            CommonToolResult denied;
            denied.error = CommonServiceError::Make(ServiceErrorCode::WL_AUTH_DENIED,"accept",
                "当前身份无权通过此工具改变运行中的世界");
            return Reply{denied.ToValue(),true};
        }
        if (!caller) return Reject(401,"unauthorized","请提供有效的宿主凭证");
        if (Player(caller)!=(name==kPlay)) return Reject(403,"forbidden","当前身份与工具所属模式不符");
        if (persistence_failed_.load()) return Reject(503,"persistence_failed","宿主存储不可用");
        if (name==kPlay) return play(caller,name,args,now,std::move(cancellation));
        if (auto failure=agent_protocol::Validate(*found,args)) return Result(std::move(*failure));
        if (cancellation && cancellation->load()) return Reject(409,"cancelled","已取消本次操作");
        if (name==kRelease) return Result(ReleaseProject(*caller,args,cancellation.get()));
        if (name==kTrial) {
            const auto action=authoring_schema::Str(args,"op");
            if (action=="apply" || action=="discard") {
                if (wb_.Authorization().ProposalsOnly(*caller))
                    return Reject(403,"forbidden","提议身份不能结束作者试运行");
            }
            return Result(HandleTrial(*caller,args,false,cancellation.get()));
        }
        if (!granted(*caller,"draft:edit",now) || !granted(*caller,"world:preview",now)) {
            const auto command=authoring_schema::Str(args,"op");
            const auto key=authoring_schema::Str(args,"world_key");
            const bool scoped_compose=name==kCompose && (command=="opening" || command=="resume" || command=="rehearse" ||
                (command=="calculate" && Member(args,"content_id") && !Member(args,"model_spec") && !Member(args,"artifact"))) &&
                !key.empty() && !Member(args,"proposal") && !Member(args,"draft_id") && !Member(args,"release_ref");
            if ((name!=kAgent && name!=kCatalog && !scoped_compose) ||
                (!(name==kAgent && command=="cancel") && !instance_editor(*caller,key)))
                return Reject(403,"forbidden","当前身份没有对应作品的创作或预览权限");
        }
        if (name==kDelivery) return Result(TransferGame(*caller,args,cancellation.get()));
        if (name==kAgent) return Result(AuthoringAgent(*caller,args,std::move(cancellation)));
        if (name==kCatalog) return Result(CreationCatalog(*caller,role,args));
        Value content;
        return Result(Compose(*caller,args,content,nullptr,cancellation.get()));
    };
    RestrictCreationTools(hooks,role);
    return hooks;
}

external::McpHttpResponse WorldLoomHostApp::HandleAgentMcp(const external::McpHttpRequest& request) {
    try {
        if (request.path=="/mcp") return mcp_transport_.HandleHttpRequest(request);
        const auto found=creation_servers_.find(request.path);
        if (found!=creation_servers_.end()) return found->second->transport.HandleHttpRequest(request);
        return {404,"Not Found",{{"Content-Type","application/json"}},
            R"({"error":"Unknown MCP endpoint","code":"WL_MCP_ENDPOINT_UNKNOWN"})"};
    } catch (const std::exception&) {
        return {500,"Internal Server Error",{{"Content-Type","application/json"}},
                R"({"ok":false,"error":"MCP request failed"})"};
    }
}

} // namespace worldloom::apps
