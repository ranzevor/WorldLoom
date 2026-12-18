#include <cmath>
#include <charconv>
#include <worldloom/package/adoption_proposal.hpp>
#include <worldloom/package/agent_extension_service.hpp>
#include <worldloom/package/definition_runtime.hpp>
#include <algorithm>
#include <chrono>
#include <limits>
#include <random>
#include <utility>

namespace worldloom::package {

namespace {

std::string ActionStage(kernel::ActionState state) {
    using kernel::ActionState;
    switch (state) {
        case ActionState::PROPOSED:return "proposed";
        case ActionState::PREPARED:return "prepared";
        case ActionState::RUNNING:return "running";
        case ActionState::WAITING:return "waiting";
        case ActionState::COMPLETED:return "completed";
        case ActionState::REJECTED:return "rejected";
        case ActionState::CANCELLED:return "cancelled";
        case ActionState::INTERRUPTED:return "interrupted";
        case ActionState::EXPIRED:return "expired";
        case ActionState::FAILED:return "failed";
    }
    return {};
}

bool ActionPending(std::string_view stage) {
    return stage=="prepared" || stage=="running" || stage=="waiting" || stage=="proposed";
}

std::uint64_t ServiceTick() {
    using namespace std::chrono;
    return static_cast<std::uint64_t>(duration_cast<seconds>(system_clock::now().time_since_epoch()).count());
}

std::string NewTaskLease() {
    std::random_device source;
    std::string seed;
    for (int i=0;i<8;++i) seed+=std::to_string(source())+".";
    return core::Sha256::HashPrefixedHex(seed);
}

bool ReadIdentifier(const core::Value& data,std::string_view key,std::uint64_t& out) {
    const auto* member=core::Member(data,key);
    if (!member) return false;
    if (const auto* n=std::get_if<core::Decimal>(&member->data)) return core::ParseJsonInteger(n->text,out);
    const auto* text=std::get_if<std::string>(&member->data);
    return text && core::ParseRevisionU64(*text,out);
}

bool ExtensionArtifactId(const ExtensionTaskRecord& task, std::string_view binary_content_id, std::string& result) {
    core::Value build_manifest = core::common_detail::MakeObject(core::Value::Object{
        {"capability_id", core::Value{task.capability_id}},
        {"source_content_id", core::Value{task.source_content_id}},
        {"dependencies", core::common_detail::ToValueArray(task.dependencies)},
        {"toolchain", core::Value{task.toolchain}},
        {"target_platform", core::Value{task.target_platform}},
        {"abi_version", core::Value{task.abi_version}},
        {"artifact_format", core::Value{task.artifact_format}},
        {"binary_content_id", core::Value{std::string(binary_content_id)}},
    });
    if (!task.entry.empty()) {
        auto& info=std::get<core::Value::Object>(build_manifest.data);
        info.emplace_back("entry",core::Value(task.entry));
        info.emplace_back("inputs",core::op_detail::ToStringArray(task.inputs));
        info.emplace_back("ports",core::op_detail::ToStringArray(task.ports));
        info.emplace_back("level",core::Value(task.extension_level));
        info.emplace_back("version",core::Value(task.model_version));
    }
    return core::ComputeValueContentId(build_manifest, result);
}

bool QueryInteger(const core::Value& value, core::i64& result) {
    if (const auto* decimal = std::get_if<core::Decimal>(&value.data))
        return core::ParseJsonInteger(decimal->text, result);
    const auto* text = std::get_if<std::string>(&value.data);
    return text && AuthoringWorkbenchService::ParseSignedI64(*text, result);
}

bool NamedArguments(const ExtensionTaskRecord& contract,const core::Value& value,std::vector<std::int64_t>& arguments) {
    const auto* named=std::get_if<core::Value::Object>(&value.data);
    if (!named || named->size()!=contract.ports.size()) return false;
    for (const auto& key:contract.ports) {
        const auto* item=core::Member(value,key);
        core::i64 number{};
        if (!item || !QueryInteger(*item,number)) return false;
        arguments.push_back(number);
    }
    return true;
}

bool Expired(const ModelComputeTaskRecord& record,std::uint64_t tick) {
    return record.status=="claimed" && record.lease_expires_at_tick<=tick;
}


bool BudgetAllows(core::BudgetService& service,const core::CommonResourceRef& source,const core::CommonScope& scope) {
    if (source.kind!="budget" || source.authority!=scope.project.authority) return false;
    const auto record=service.GetBudget(source);
    return record && record->Covers(scope) && record->active && !record->closed &&
        (record->unit=="model_evaluations" || record->unit=="compute_units");
}

// One unit covers one execution of a pinned artifact or one conforming delivery
// from a contracted provider. A lease, a read and a reused result cost no unit.
class EvaluationCharge {
    core::BudgetService& service_;
    std::string id_;
    core::CommonResourceRef receipt_;
    bool active_{};
public:
    explicit EvaluationCharge(core::BudgetService& service):service_(service) {}
    EvaluationCharge(const EvaluationCharge&)=delete;
    EvaluationCharge& operator=(const EvaluationCharge&)=delete;

    bool Begin(const ModelComputeTaskRecord& task,const core::CommonResourceRef& operation,std::string& error) {
        if (!task.budget) return true;
        if (!task.scope || !BudgetAllows(service_,*task.budget,*task.scope)) {
            error="指定预算未生效、已关闭或不适用";
            return false;
        }
        id_="model-"+operation.id;
        receipt_={operation.authority,"metering_receipt","meter-"+id_};
        core::CommonServiceError reason;
        if (!service_.ReserveBudget(id_,*task.budget,operation,1,core::AdmissionShortfallPolicy::REJECT_IMMEDIATELY,
                                    std::nullopt,nullptr,&reason)) {
            error=reason.reason.empty()?"模型计算预算不足":reason.reason;
            return false;
        }
        if (!service_.MarkReservationInFlight(id_,id_)) {
            (void)service_.CancelReservation(id_);
            error="模型计算预约已失效";
            return false;
        }
        active_=true;
        return true;
    }

    bool Close(ModelComputeTaskRecord& task) {
        if (!active_) return true;
        task.last_charge=id_;
        active_=false;
        if (service_.SettleReservation(id_,1,receipt_,"settle-"+id_)) {
            ++task.metered_units;
            return true;
        }
        (void)service_.MarkMeteringUnknown(id_);
        return false;
    }
    ~EvaluationCharge() {
        if (active_) {
            try {(void)service_.MarkMeteringUnknown(id_);} catch (...) {}
        }
    }
};

bool BindReadings(const core::Value& specification,const kernel::WorldSnapshot& state,const std::string& revision,core::Value& input,
                  std::string& error) {
    using core::Value;
    const auto fail=[&](std::string message){error=std::move(message);return false;};
    const auto view=TaskProgram::Text(specification,"view");
    const auto* raw=core::Member(specification,"ports");
    const auto* ports=raw?std::get_if<Value::Object>(&raw->data):nullptr;
    auto* target=std::get_if<Value::Object>(&input.data);
    if (!ports || ports->empty() || ports->size()>64 || !target ||
        (view!="author" && view!="actor") || std::get<Value::Object>(specification.data).size()!=2)
        return fail("请指定 author 或 actor 读取视角、1 至 64 个来源端口和具名常量输入");
    const auto scalar=[](const kernel::PropertyValue& value)->std::optional<Value> {
        const auto& stored=value.StorageValue();
        if (const auto* n=std::get_if<core::u64>(&stored)) return Value(core::Decimal{std::to_string(*n)});
        if (const auto* n=std::get_if<core::i64>(&stored)) return Value(core::Decimal{std::to_string(*n)});
        if (const auto* n=std::get_if<core::f64>(&stored)) {
            if (!std::isfinite(*n)) return {};
            char buffer[64]{};
            const auto encoded=std::to_chars(buffer,buffer+sizeof(buffer),*n);
            if (encoded.ec!=std::errc{}) return {};
            return Value(core::Decimal{std::string(buffer,encoded.ptr)});
        }
        if (const auto* b=std::get_if<bool>(&stored)) return Value(*b);
        if (const auto* text=std::get_if<std::string>(&stored)) return Value(*text);
        return {};
    };
    const auto id=[](const Value& row,const char* key,core::u64& number){
        const auto* item=core::Member(row,key);
        if (!item) return false;
        const auto* numeric=std::get_if<core::Decimal>(&item->data);
        const auto* text=std::get_if<std::string>(&item->data);
        return (numeric || text) && core::ParseJsonInteger(numeric?numeric->text:*text,number) && number;
    };
    for (const auto& [name,source]:*ports) {
        if (name.empty() || !core::ValidUtf8(name,128) || core::Member(input,name))
            return fail("读取端口名称为空、过长或已由其他输入提供 "+name);
        if (source==Value("time")) target->emplace_back(name,Value(core::Decimal{std::to_string(state.time)}));
        else if (source==Value("revision")) {
            core::u64 number{};
            if (!core::ParseRevisionU64(revision,number)) return fail("来源修订没有数值表示");
            target->emplace_back(name,Value(core::Decimal{std::to_string(number)}));
        }
        else {
            core::u64 entity{},field{};
            if (!id(source,"entity_id",entity) || !id(source,"field_id",field) ||
                !std::in_range<core::u32>(field) || std::get<Value::Object>(source.data).size()!=2)
                return fail("请为 "+name+" 指定对象和属性编号、time 或 revision");
            const auto property=state.ReadField(kernel::PersistentIdentity{entity},static_cast<core::u32>(field));
            auto value=property?scalar(*property):std::optional<Value>{};
            if (!value) return fail("当前视角中没有可交付给 "+name+" 的属性读数");
            target->emplace_back(name,std::move(*value));
        }
    }
    return true;
}

bool ReadingGrant(const ModelComputeTaskRecord& task,const auto& access,std::string_view now) {
    if (!task.readings) return true;
    const auto& kind=task.world_boundary.resource.kind;
    return task.requester && task.scope &&
        access.HasActiveGrant(*task.requester,"model_task:request",*task.scope,now) &&
        access.HasActiveGrant(*task.requester,kind=="world_draft"?"draft:read":"world:query",*task.scope,now) &&
        (kind=="world" || access.HasActiveGrant(*task.requester,"world:preview",*task.scope,now)) &&
        (TaskProgram::Text(*task.readings,"view")=="actor" ||
         access.HasActiveGrant(*task.requester,"draft:edit",*task.scope,now));
}

core::Value ModelReceipt(const ModelComputeTaskRecord& task,const core::CommonPrincipalRef& caller) {
    auto data=task.ToValue();
    auto& fields=std::get<core::Value::Object>(data.data);
    const bool requester=task.requester==caller;
    const bool leased=task.claimed_by==caller && task.status=="claimed" && !Expired(task,ServiceTick());
    std::erase_if(fields,[&](const auto& field) {
        if (field.first=="readings") return !requester;
        if (field.first=="active_lease_token") return !leased;
        if (field.first=="input") return !requester && !leased;
        return false;
    });
    return data;
}

void IncludeComputation(core::Value::Object& fields,const ModelComputeTaskRecord& task) {
    fields.emplace_back("execution",core::Value(task.execution));
    if (task.reused_from) fields.emplace_back("reused_from",task.reused_from->ToValue());
    if (!task.budget) return;
    fields.emplace_back("budget_ref",task.budget->ToValue());
    fields.emplace_back("metered_units",core::Value(std::to_string(task.metered_units)));
    if (!task.last_charge.empty()) fields.emplace_back("last_charge",core::Value(task.last_charge));
}

core::Value TaskView(const ModelComputeTaskRecord& record,bool include_data,std::uint64_t tick) {
    const bool expired=Expired(record,tick);
    core::Value::Object view{
        {"task_ref",record.task_ref.ToValue()},{"model_ref",record.model_ref.ToValue()},
        {"capability_id",core::Value(record.capability_id)},{"world_boundary",record.world_boundary.ToValue()},
        {"status",core::Value(expired ? "open" : record.status)},{"task_category",core::Value(record.task_category)},
        {"adopted",core::Value(record.adopted)}};
    if (record.status=="claimed" && !expired)
        view.emplace_back("lease_expires_at_tick",core::Value(core::FormatRevisionU64(record.lease_expires_at_tick)));
    if (include_data) {
        IncludeComputation(view,record);
        if (record.parent_task) view.emplace_back("parent_task",record.parent_task->ToValue());
        view.emplace_back("input",record.input);
        if (record.adopted_result) view.emplace_back("result",record.adopted_result->ToValue());
        if (record.candidate) view.emplace_back("candidate",record.candidate->ToValue());
        if (!record.candidate_id.empty()) view.emplace_back("candidate_id",core::Value(record.candidate_id));
        if (!record.review_note.empty()) view.emplace_back("review_note",core::Value(record.review_note));
        if (record.claimed_by && !expired) view.emplace_back("provider",record.claimed_by->ToValue());
    }
    return core::Value(std::move(view));
}


struct QueryCase {
    std::vector<core::i64> arguments;
    core::i64 expected{};
};

bool ReadQueryCase(const core::Value& row, QueryCase& sample) {
    const auto* args = core::Member(row, "args");
    const auto* values = args ? std::get_if<core::Value::Array>(&args->data) : nullptr;
    const auto* expected = core::Member(row, "expected");
    if (!values || values->empty() || values->size()>16 || !expected || !QueryInteger(*expected,sample.expected)) return false;
    sample.arguments.clear();
    for (const auto& value:*values) if (!QueryInteger(value,sample.arguments.emplace_back())) return false;
    return true;
}

bool ScalarValue(const core::Value& raw) {
    if (const auto* text=std::get_if<std::string>(&raw.data)) return core::ValidUtf8(*text,1024);
    if (std::holds_alternative<bool>(raw.data)) return true;
    const auto* number=std::get_if<core::Decimal>(&raw.data);
    if (!number) return false;
    double parsed{};
    const auto* end=number->text.data()+number->text.size();
    const auto [ptr,ec]=std::from_chars(number->text.data(),end,parsed);
    return ec==std::errc{} && ptr==end && std::isfinite(parsed) && std::abs(parsed)<=9007199254740991.;
}

bool ScalarPorts(const ExtensionTaskRecord& task,const core::Value& inputs,core::Value::Array& args) {
    const auto* values=std::get_if<core::Value::Object>(&inputs.data);
    if (!values || values->size()!=task.ports.size()) return false;
    for (const auto& port:task.ports) {
        const auto* value=core::Member(inputs,port);
        if (!value || !ScalarValue(*value)) return false;
        args.push_back(*value);
    }
    return true;
}

bool ScalarCase(const ExtensionTaskRecord& task,const core::Value& row) {
    const auto* raw=core::Member(row,"args");
    const auto* values=raw?std::get_if<core::Value::Array>(&raw->data):nullptr;
    const auto* expected=core::Member(row,"expected");
    return expected && ScalarValue(*expected) && values && values->size()==task.ports.size() &&
        (task.extension_level!="L4_CORE_SEMANTICS" || std::holds_alternative<bool>(expected->data)) &&
        std::all_of(values->begin(),values->end(),ScalarValue);
}

bool HasPassingCases(const ExtensionTaskRecord& task) {
    if (task.toolchain=="worldloom_scalar") {
        return !task.test_inputs.empty() && std::all_of(task.test_inputs.begin(),task.test_inputs.end(),[&](const auto& row){
            const auto* result=core::Member(row,"result");
            return result && ScalarCase(task,row) && *result==*core::Member(row,"expected");
        });
    }
    return !task.test_inputs.empty() && std::all_of(task.test_inputs.begin(), task.test_inputs.end(), [](const auto& row) {
        QueryCase sample;
        core::i64 actual{};
        const auto* result = core::Member(row, "result");
        return result && ReadQueryCase(row, sample) && QueryInteger(*result, actual) && actual == sample.expected;
    });
}

} // namespace

bool ExtensionFlow::Bind(const ExtensionTaskRecord& root,const Resolve& resolve,std::string& reason) {
    nodes.clear();
    ports.clear();
    std::map<core::CommonVersionRef,std::size_t> compiled;
    std::set<core::CommonVersionRef> active;
    const auto fail=[&](std::string message) {reason=std::move(message);return false;};
    const auto emit=[&](auto&& self,const ExtensionTaskRecord& current)->bool {
        if ((current.inputs.empty() && current.toolchain!="worldloom_scalar") || current.inputs.size()>16 || current.dependencies.size()>current.inputs.size())
            return fail("Invalid argument declaration for "+current.capability_id);
        std::map<std::string,core::CommonVersionRef> plugs;
        for (const auto& dependency:current.dependencies) {
            if (!dependency.role.starts_with("input:")) return fail("Bind each dependency to input:<parameter>");
            const auto port=dependency.role.substr(6);
            if (std::find(current.inputs.begin(),current.inputs.end(),port)==current.inputs.end() ||
                !plugs.emplace(port,dependency.reference).second) return fail("Unknown or duplicated input "+port);
        }
        Node call{&current,{}};
        for (const auto& name:current.inputs) {
            const auto plugged=plugs.find(name);
            if (plugged==plugs.end()) {
                const auto port=std::find(ports.begin(),ports.end(),name);
                const auto index=static_cast<std::size_t>(port-ports.begin());
                if (port==ports.end()) ports.push_back(name);
                if (ports.size()>16) return fail("A model may expose at most sixteen named inputs");
                call.arguments.push_back({true,index});
                continue;
            }
            const auto& ref=plugged->second;
            if (!compiled.contains(ref)) {
                const auto* other=resolve(ref);
                if (!other || other->stage!="registered" || other->built_artifact_ref!=ref ||
                    !other->scope || !root.scope || other->scope->project!=root.scope->project)
                    return fail("Dependency version unavailable for "+name);
                if (current.extension_level=="L3_MODEL" && other->extension_level!="L3_MODEL")
                    return fail("A domain model cannot invoke a core semantic extension");
                if (current.toolchain=="worldloom_scalar") {
                    if (other->toolchain!="worldloom_scalar" && other->toolchain!="wasm_c_subset")
                        return fail("可移植模型的端口只能连接可移植制品");
                } else if (other->toolchain=="worldloom_scalar" ||
                    (current.toolchain=="wasm_c_subset" && other->toolchain!="wasm_c_subset"))
                    return fail("整数制品需要兼容的整数接口，混合类型请使用可移植组合");
                if (active.size()>=63 || !active.insert(ref).second || (root.built_artifact_ref && root.built_artifact_ref==ref))
                    return fail("Recursive or oversized model dependency graph");
                if (!self(self,*other)) return false;
                active.erase(ref);
                compiled.emplace(ref,nodes.size()-1);
            }
            call.arguments.push_back({false,compiled.at(ref)});
        }
        if (nodes.size()>=64) return fail("A model may use at most 64 distinct calls");
        nodes.push_back(std::move(call));
        return true;
    };
    return emit(emit,root);
}

bool AgentExtensionWorkbench::BindFlowLocked(const ExtensionTaskRecord& task,ExtensionFlow& graph,
                                            std::string& diagnostic) const {
    return graph.Bind(task,[&](const core::CommonVersionRef& version)->const ExtensionTaskRecord* {
        const auto found=model_versions_.find(version);
        if (found==model_versions_.end() || !found->second.test_passed) return nullptr;
        const auto registered=exec_.GetModelExecutionBinding(version);
        if (!registered || registered->artifact_content_id!=version.content_id ||
            (registered->lifecycle_stage!=CatalogModelLifecycleStage::REGISTERED &&
             registered->lifecycle_stage!=CatalogModelLifecycleStage::ADOPTED)) return nullptr;
        const auto record=extension_tasks_.find(found->second.source_task_ref);
        return record==extension_tasks_.end() ? nullptr : &record->second;
    },diagnostic);
}

bool AgentExtensionWorkbench::BuildScalarLocked(const ExtensionTaskRecord& task,CompiledScalar& result,
        std::string& diagnostic,bool loading) const {
    if (!external_bindings_.build_scalar) {diagnostic="本宿主未绑定可移植计算运行时";return false;}
    ExtensionFlow graph;
    if (loading) {
        // The binding index is still being restored. Resolve only immutable,
        // registered source revisions pinned by the stored artifact manifest.
        if (!graph.Bind(task,[&](const core::CommonVersionRef& ref)->const ExtensionTaskRecord* {
            for (const auto& [_,source]:extension_tasks_) {
                if (source.stage=="registered" && source.built_artifact_ref==ref &&
                    source.tested_artifact_content_id==ref.content_id && HasPassingCases(source)) return &source;
            }
            return nullptr;
        },diagnostic)) return false;
    } else if (!BindFlowLocked(task,graph,diagnostic)) return false;
    if (graph.ports!=task.ports) {diagnostic="模型编译时的输入端口已变化";return false;}
    return external_bindings_.build_scalar(graph,result,diagnostic) && result.evaluate && !result.content_id.empty();
}

bool AgentExtensionWorkbench::CalculateScalar(const core::CommonVersionRef& ref,const core::Value& values,
    core::Value& result,std::string& error) const {
    std::lock_guard guard(mutex_);
    return CalculateScalarLocked(ref,values,result,error);
}

bool AgentExtensionWorkbench::CalculateScalarLocked(const core::CommonVersionRef& ref,const core::Value& values,
    core::Value& result,std::string& error) const {
    const auto engine=scalar_versions_.find(ref);
    const auto version=model_versions_.find(ref);
    const auto binding=exec_.GetModelExecutionBinding(ref);
    if (engine==scalar_versions_.end() || version==model_versions_.end() || !binding ||
        binding->profile_kind!=ExecutionProfileKind::PORTABLE_SCALAR || binding->artifact_content_id!=ref.content_id ||
        (binding->lifecycle_stage!=CatalogModelLifecycleStage::REGISTERED && binding->lifecycle_stage!=CatalogModelLifecycleStage::ADOPTED)) {
        error="指定版本的计算绑定不可用";
        return false;
    }
    const auto at=extension_tasks_.find(version->second.source_task_ref);
    core::Value::Array args;
    if (at==extension_tasks_.end() || !ScalarPorts(at->second,values,args)) {
        error="请按模型端口名称提供数值、文字或开关";
        return false;
    }
    ExtensionFlow graph;
    if (!BindFlowLocked(at->second,graph,error) || graph.ports!=at->second.ports) return false;
    if (!engine->second.evaluate(args,result,error)) return false;
    if (at->second.extension_level=="L4_CORE_SEMANTICS" && !std::holds_alternative<bool>(result.data)) {
        error="语义谓词必须返回开关值";
        return false;
    }
    return true;
}

bool AgentExtensionWorkbench::PrepareInvocationLocked(const ExtensionFlow& graph,std::span<const std::int64_t> arguments,
        std::vector<std::int64_t>& bound,std::string& diagnostic) const {
    if (arguments.size()!=graph.ports.size() || graph.nodes.empty()) {
        diagnostic="Argument count does not match the published interface";
        return false;
    }
    std::vector<std::int64_t> values;
    values.reserve(graph.nodes.size());
    for (const auto& call:graph.nodes) {
        bound.clear();
        for (const auto& src:call.arguments) bound.push_back(src.external ? arguments[src.index] : values.at(src.index));
        if (&call==&graph.nodes.back()) return true;
        auto& output=values.emplace_back();
        if (!call.task->built_artifact_ref || !InvokeModelLocked(*call.task->built_artifact_ref,bound,output)) {
            diagnostic="Cannot evaluate dependency "+call.task->capability_id+"@"+call.task->model_version;
            return false;
        }
    }
    return false;
}

std::string ExtensionTaskRecord::ImplementationId() const {
    using core::Value;
    std::string key;
    const Value definition(Value::Array{Value(capability_id),Value(model_version),Value(extension_level),Value(toolchain),
        Value(target_platform),Value(abi_version),Value(entry),core::op_detail::ToStringArray(inputs),
        core::op_detail::ToStringArray(ports),core::common_detail::ToValueArray(dependencies),
        Value(description),Value(source_content_id)});
    return core::ComputeValueContentId(definition,key)?key:std::string{};
}

core::Value ExtensionTaskRecord::ToValue() const {
    core::Value::Object e;
    core::common_detail::PutField(e, "task_ref", task_ref.ToValue());
    if (creator) core::common_detail::PutField(e,"creator",creator->ToValue());
    if (scope) core::common_detail::PutField(e,"scope",scope->ToValue());
    core::common_detail::PutField(e, "extension_level", core::Value{extension_level});
    core::common_detail::PutField(e, "capability_id", core::Value{capability_id});
    core::common_detail::PutField(e, "model_id", core::Value{model_id});
    core::common_detail::PutField(e, "model_version", core::Value{model_version});
    if (parent_task_ref) core::common_detail::PutField(e, "parent_task_ref", parent_task_ref->ToValue());
    if (work_order) core::common_detail::PutField(e,"work_order",work_order->ToValue());
    if (target_draft) core::common_detail::PutField(e, "target_draft", target_draft->ToValue());
    core::common_detail::PutField(e, "workspace_ref", workspace_ref.ToValue());
    core::common_detail::PutField(e, "target_platform", core::Value{target_platform});
    core::common_detail::PutField(e, "abi_version", core::Value{abi_version});
    core::common_detail::PutField(e, "toolchain", core::Value{toolchain});
    core::common_detail::PutField(e,"entry",core::Value{entry});
    core::common_detail::PutField(e,"inputs",core::op_detail::ToStringArray(inputs));
    core::common_detail::PutField(e,"ports",core::op_detail::ToStringArray(ports));
    core::common_detail::PutField(e, "source_code", core::Value{source_code});
    core::common_detail::PutField(e, "source_content_id", core::Value{source_content_id});
    if (!source_content_id.empty()) e.emplace_back("implementation_id",core::Value(ImplementationId()));
    core::common_detail::PutField(e, "description", core::Value{description});
    core::common_detail::PutField(e, "dependencies", core::common_detail::ToValueArray(dependencies));
    core::common_detail::PutField(e, "stage", core::Value{stage});
    if (built_artifact_ref) core::common_detail::PutField(e, "built_artifact_ref", built_artifact_ref->ToValue());
    core::common_detail::PutField(e, "built_artifact_content_id", core::Value{built_artifact_content_id});
    core::common_detail::PutField(e, "tested_artifact_content_id", core::Value{tested_artifact_content_id});
    core::common_detail::PutField(e, "test_inputs", core::Value{test_inputs});
    core::common_detail::PutField(e, "diagnostics", core::op_detail::ToStringArray(diagnostics));
    core::common_detail::PutField(e, "artifact_format", core::Value{artifact_format});
    core::common_detail::PutField(e, "compiled_wasm_hex", core::Value{compiled_wasm_hex});
    core::common_detail::PutField(e, "compiled_binary_path", core::Value{compiled_binary_path});
    return core::common_detail::MakeObject(std::move(e));
}

bool ExtensionTaskRecord::FromValue(const core::Value& v, ExtensionTaskRecord& out) {
    ExtensionTaskRecord r;
    const core::Value* ti_val = core::Member(v, "test_inputs");
    const auto* ti_arr = ti_val ? std::get_if<core::Value::Array>(&ti_val->data) : nullptr;
    if (!core::common_detail::ReadStruct(v, "task_ref", r.task_ref) ||
        !core::common_detail::ReadOptStruct(v,"creator",r.creator) ||
        !core::common_detail::ReadOptStruct(v,"scope",r.scope) ||
        !core::common_detail::ReadString(v, "extension_level", r.extension_level) ||
        !core::common_detail::ReadString(v, "capability_id", r.capability_id) ||
        !core::common_detail::ReadString(v, "model_id", r.model_id) ||
        !core::common_detail::ReadString(v, "model_version", r.model_version) ||
        !core::common_detail::ReadOptStruct(v, "parent_task_ref", r.parent_task_ref) ||
        !core::common_detail::ReadOptStruct(v,"work_order",r.work_order) ||
        !core::common_detail::ReadOptStruct(v, "target_draft", r.target_draft) ||
        !core::common_detail::ReadStruct(v, "workspace_ref", r.workspace_ref) ||
        !core::common_detail::ReadString(v, "target_platform", r.target_platform) ||
        !core::common_detail::ReadString(v, "abi_version", r.abi_version) ||
        !core::common_detail::ReadString(v, "toolchain", r.toolchain) ||
        !core::common_detail::ReadString(v, "source_code", r.source_code) ||
        !core::common_detail::ReadString(v, "source_content_id", r.source_content_id) ||
        !core::common_detail::ReadString(v, "description", r.description) ||
        !core::common_detail::ReadArray(v, "dependencies", r.dependencies) ||
        !core::common_detail::ReadString(v, "stage", r.stage) ||
        !core::common_detail::ReadOptStruct(v, "built_artifact_ref", r.built_artifact_ref) ||
        !core::common_detail::ReadString(v, "built_artifact_content_id", r.built_artifact_content_id) ||
        !core::common_detail::ReadString(v, "tested_artifact_content_id", r.tested_artifact_content_id) ||
        ti_arr == nullptr ||
        !core::op_detail::ReadStringArray(v, "diagnostics", r.diagnostics)) {
        return false;
    }
    (void)core::common_detail::ReadString(v, "artifact_format", r.artifact_format);
    (void)core::common_detail::ReadString(v, "compiled_wasm_hex", r.compiled_wasm_hex);
    (void)core::common_detail::ReadString(v, "compiled_binary_path", r.compiled_binary_path);
    if (!core::op_detail::ReadStringArray(v,"ports",r.ports)) return false;
    if (core::Member(v,"entry") && !core::common_detail::ReadString(v,"entry",r.entry)) return false;
    if (core::Member(v,"inputs") && !core::op_detail::ReadStringArray(v,"inputs",r.inputs)) return false;
    r.test_inputs = *ti_arr;
    out = std::move(r);
    return true;
}

core::Value RegisteredModelArtifact::ToValue() const {
    core::Value::Object e;
    core::common_detail::PutField(e, "model_ref", model_ref.ToValue());
    core::common_detail::PutField(e, "capability_id", core::Value{capability_id});
    core::common_detail::PutField(e, "extension_level", core::Value{extension_level});
    core::common_detail::PutField(e, "source_task_ref", source_task_ref.ToValue());
    core::common_detail::PutField(e, "source_content_id", core::Value{source_content_id});
    core::common_detail::PutField(e, "artifact_content_id", core::Value{artifact_content_id});
    core::common_detail::PutField(e, "description", core::Value{description});
    core::common_detail::PutField(e, "dependencies", core::common_detail::ToValueArray(dependencies));
    core::common_detail::PutField(e, "test_inputs", core::Value{test_inputs});
    core::common_detail::PutField(e, "test_passed", core::Value{test_passed});
    core::common_detail::PutField(
        e, "adopted_world_releases", core::common_detail::ToValueArray(adopted_world_releases));
    core::common_detail::PutField(e, "artifact_format", core::Value{artifact_format});
    core::common_detail::PutField(e, "compiled_wasm_hex", core::Value{compiled_wasm_hex});
    core::common_detail::PutField(e, "compiled_binary_path", core::Value{compiled_binary_path});
    return core::common_detail::MakeObject(std::move(e));
}

bool RegisteredModelArtifact::FromValue(const core::Value& v, RegisteredModelArtifact& out) {
    RegisteredModelArtifact m;
    const core::Value* ti_val = core::Member(v, "test_inputs");
    const auto* ti_arr = ti_val ? std::get_if<core::Value::Array>(&ti_val->data) : nullptr;
    if (!core::common_detail::ReadStruct(v, "model_ref", m.model_ref) ||
        !core::common_detail::ReadString(v, "capability_id", m.capability_id) ||
        !core::common_detail::ReadString(v, "extension_level", m.extension_level) ||
        !core::common_detail::ReadStruct(v, "source_task_ref", m.source_task_ref) ||
        !core::common_detail::ReadString(v, "source_content_id", m.source_content_id) ||
        !core::common_detail::ReadString(v, "artifact_content_id", m.artifact_content_id) ||
        !core::common_detail::ReadString(v, "description", m.description) ||
        !core::common_detail::ReadArray(v, "dependencies", m.dependencies) ||
        ti_arr == nullptr ||
        !core::common_detail::ReadBool(v, "test_passed", m.test_passed) ||
        !core::common_detail::ReadArray(v, "adopted_world_releases", m.adopted_world_releases)) {
        return false;
    }
    (void)core::common_detail::ReadString(v, "artifact_format", m.artifact_format);
    (void)core::common_detail::ReadString(v, "compiled_wasm_hex", m.compiled_wasm_hex);
    (void)core::common_detail::ReadString(v, "compiled_binary_path", m.compiled_binary_path);
    m.test_inputs = *ti_arr;
    out = std::move(m);
    return true;
}

core::Value ModelComputeTaskRecord::ToValue() const {
    core::Value::Object e;
    IncludeComputation(e,*this);
    if (readings) e.emplace_back("readings",*readings);
    if (requester) core::common_detail::PutField(e,"requester",requester->ToValue());
    if (parent_task) core::common_detail::PutField(e,"parent_task",parent_task->ToValue());
    if (scope) core::common_detail::PutField(e,"scope",scope->ToValue());
    if (provider) core::common_detail::PutField(e,"provider",provider->ToValue());
    core::common_detail::PutField(e, "task_ref", task_ref.ToValue());
    core::common_detail::PutField(e, "capability_id", core::Value{capability_id});
    core::common_detail::PutField(e, "model_ref", model_ref.ToValue());
    core::common_detail::PutField(e, "task_category", core::Value{task_category});
    core::common_detail::PutField(e, "read_view", core::Value{read_view});
    core::common_detail::PutField(e, "world_boundary", world_boundary.ToValue());
    core::common_detail::PutField(e, "input", input);
    core::common_detail::PutField(e, "status", core::Value{status});
    core::common_detail::PutField(e, "active_lease_token", core::Value{active_lease_token});
    if (claimed_by) core::common_detail::PutField(e, "claimed_by", claimed_by->ToValue());
    core::common_detail::PutField(e, "lease_expires_at_tick", core::Value{core::FormatRevisionU64(lease_expires_at_tick)});
    core::common_detail::PutField(e, "adopted", core::Value{adopted});
    if (adopted_result) core::common_detail::PutField(e, "adopted_result", adopted_result->ToValue());
    if (candidate) e.emplace_back("candidate",candidate->ToValue());
    if (!candidate_id.empty()) e.emplace_back("candidate_id",core::Value(candidate_id));
    if (!review_note.empty()) e.emplace_back("review_note",core::Value(review_note));
    return core::common_detail::MakeObject(std::move(e));
}

bool ModelComputeTaskRecord::FromValue(const core::Value& v, ModelComputeTaskRecord& out) {
    ModelComputeTaskRecord task;
    if (const auto* source=core::Member(v,"readings")) {
        if (!std::holds_alternative<core::Value::Object>(source->data) || !core::Member(*source,"ports")) return false;
        task.readings=*source;
    }
    const auto* input = core::Member(v, "input");
    if (!input || !core::common_detail::ReadStruct(v, "task_ref", task.task_ref) ||
        !core::common_detail::ReadOptStruct(v,"requester",task.requester) ||
        !core::common_detail::ReadOptStruct(v,"parent_task",task.parent_task) ||
        !core::common_detail::ReadOptStruct(v,"scope",task.scope) ||
        !core::common_detail::ReadOptStruct(v,"provider",task.provider) ||
        !core::common_detail::ReadStruct(v, "model_ref", task.model_ref) ||
        !core::common_detail::ReadString(v, "capability_id", task.capability_id) ||
        !core::common_detail::ReadString(v, "task_category", task.task_category) ||
        !core::common_detail::ReadString(v, "read_view", task.read_view) ||
        !core::common_detail::ReadStruct(v, "world_boundary", task.world_boundary) ||
        !core::common_detail::ReadString(v, "status", task.status) ||
        !core::common_detail::ReadString(v, "active_lease_token", task.active_lease_token) ||
        !core::common_detail::ReadOptStruct(v, "claimed_by", task.claimed_by) ||
        !core::op_detail::ReadU64String(v, "lease_expires_at_tick", task.lease_expires_at_tick) ||
        !core::common_detail::ReadBool(v, "adopted", task.adopted) ||
        !core::common_detail::ReadOptStruct(v, "adopted_result", task.adopted_result) ||
        task.adopted != task.adopted_result.has_value() ||
        !core::common_detail::ReadOptStruct(v,"candidate",task.candidate)) return false;
    if (!core::common_detail::ReadOptStruct(v,"budget_ref",task.budget) ||
        !core::common_detail::ReadOptStruct(v,"reused_from",task.reused_from) ||
        (core::Member(v,"execution") && !core::common_detail::ReadString(v,"execution",task.execution)) ||
        (core::Member(v,"metered_units") && !core::op_detail::ReadU64String(v,"metered_units",task.metered_units)) ||
        (core::Member(v,"last_charge") && !core::common_detail::ReadString(v,"last_charge",task.last_charge)) ||
        (task.execution!="leased" && task.execution!="host" && task.execution!="reuse")) return false;
    (void)core::common_detail::ReadString(v,"candidate_id",task.candidate_id);
    (void)core::common_detail::ReadString(v,"review_note",task.review_note);
    if ((task.status=="submitted")!=task.candidate.has_value() || (task.candidate && task.candidate_id.empty())) return false;
    task.input = *input;
    out = std::move(task);
    return true;
}

core::Value ActionExecutionResult::ToValue() const {
    core::Value::Object e;
    core::common_detail::PutField(e, "operation_ref", operation_ref.ToValue());
    core::common_detail::PutField(e, "world_ref", world_ref.ToValue());
    core::common_detail::PutField(e, "action", core::Value{action});
    core::common_detail::PutField(e, "stage", core::Value{stage});
    core::common_detail::PutField(e, "start_time", core::Value{std::to_string(start_time)});
    if (completion_time) e.emplace_back("completion_time",core::Value(std::to_string(*completion_time)));
    if (cost) e.emplace_back("cost",core::Value(std::to_string(*cost)));
    if (scope) e.emplace_back("scope",scope->ToValue());
    if (first_revision) e.emplace_back("first_revision",core::Value(core::FormatRevisionU64(*first_revision)));
    if (action_id) core::common_detail::PutField(e, "action_id", core::Value{core::FormatRevisionU64(*action_id)});
    if (revision) core::common_detail::PutField(e, "revision", core::Value{core::FormatRevisionU64(*revision)});
    if (from_task) e.emplace_back("from_task",*from_task);
    core::common_detail::PutField(e, "model_artifacts", core::common_detail::ToValueArray(model_artifacts));
    core::common_detail::PutField(e, "reason", core::Value{reason});
    return core::common_detail::MakeObject(std::move(e));
}

bool ActionExecutionResult::FromValue(const core::Value& v, ActionExecutionResult& out) {
    ActionExecutionResult action;
    if (const auto* link=core::Member(v,"from_task")) action.from_task=*link;
    auto number = [&](const char* key, std::int64_t& value) {
        std::string text;
        return core::common_detail::ReadString(v, key, text) && AuthoringWorkbenchService::ParseSignedI64(text, value);
    };
    if (!core::common_detail::ReadStruct(v, "operation_ref", action.operation_ref) ||
        !core::common_detail::ReadStruct(v, "world_ref", action.world_ref) ||
        !core::common_detail::ReadString(v, "action", action.action) ||
        !core::common_detail::ReadString(v, "stage", action.stage) ||
        !number("start_time", action.start_time) || (core::Member(v,"completion_time") && !number("completion_time",action.completion_time.emplace())) ||
        (core::Member(v,"cost") && !number("cost",action.cost.emplace())) ||
        (core::Member(v,"scope") && !core::common_detail::ReadStruct(v,"scope",action.scope.emplace())) ||
        (core::Member(v,"first_revision") && !core::op_detail::ReadU64String(v,"first_revision",action.first_revision.emplace())) ||
        !core::common_detail::ReadArray(v, "model_artifacts", action.model_artifacts) ||
        !core::common_detail::ReadString(v, "reason", action.reason)) return false;
    if (core::Member(v, "action_id") && !core::op_detail::ReadU64String(v, "action_id", action.action_id.emplace())) return false;
    if (core::Member(v, "revision") && !core::op_detail::ReadU64String(v, "revision", action.revision.emplace())) return false;
    out = std::move(action);
    return true;
}

AgentExtensionWorkbench::AgentExtensionWorkbench(AuthoringWorkbenchService& wb, ModelExecutionService& exec): wb_(wb), exec_(exec) {}

AgentExtensionWorkbench::~AgentExtensionWorkbench() {
    native_libs_by_content_.clear();
    integer_models_.clear();
    wasm_modules_by_content_.clear();
    if (!auto_artifact_dir_.empty()) {
        std::error_code ec;
        std::filesystem::remove_all(core::PlatformPath(auto_artifact_dir_), ec);
    }
}

void AgentExtensionWorkbench::SetArtifactOutputDirectory(std::string dir_path) {
    std::lock_guard<std::mutex> lock(mutex_);
    custom_artifact_dir_ = std::move(dir_path);
}

std::optional<std::vector<core::u8>> AgentExtensionWorkbench::GetCompiledWasmBytes(std::string_view capability_id) const {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto it = models_by_capability_.find(std::string(capability_id));
    if (it==models_by_capability_.end()) return std::nullopt;
    const auto& model=model_versions_.at(it->second);
    if (model.compiled_wasm_hex.empty()) return std::nullopt;
    std::vector<core::u8> bytes;
    if (!ext_detail::DecodeHexBytes(model.compiled_wasm_hex, bytes)) return std::nullopt;
    return bytes;
}

std::shared_ptr<DynamicLibraryHandle> AgentExtensionWorkbench::GetLoadedNativeLibrary(std::string_view capability_id) const {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto active=models_by_capability_.find(std::string(capability_id));
    if (active==models_by_capability_.end()) return {};
    const auto it=native_libs_by_content_.find(active->second.content_id);
    return it == native_libs_by_content_.end() ? nullptr : it->second;
}

bool AgentExtensionWorkbench::EvaluateRegisteredCapabilityI64(
        std::string_view capability_id,
        std::span<const std::int64_t> arguments,
        std::int64_t& out_val
    ) const {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto current=models_by_capability_.find(std::string(capability_id));
    return current!=models_by_capability_.end() && EvaluateModelI64Locked(current->second,arguments,out_val);
}

std::optional<RegisteredModelArtifact> AgentExtensionWorkbench::RegisteredVersion(
        const core::CommonVersionRef& model) const {
    std::lock_guard guard(mutex_);
    const auto entry=model_versions_.find(model);
    if (entry==model_versions_.end()) return std::nullopt;
    return entry->second;
}

bool AgentExtensionWorkbench::EvaluateRegisteredModelI64(const core::CommonVersionRef& model,
        std::span<const std::int64_t> arguments,std::int64_t& out_val) const {
    std::lock_guard guard(mutex_);
    return EvaluateModelI64Locked(model,arguments,out_val);
}

core::Value AgentExtensionWorkbench::RegisteredInterfaces() const {
    std::lock_guard guard(mutex_);
    core::Value::Array entries;
    for (const auto& [version,model]:model_versions_) {
        const auto& task=extension_tasks_.at(model.source_task_ref);
        const auto binding=exec_.GetModelExecutionBinding(version);
        if (!binding || binding->artifact_content_id!=version.content_id ||
            (binding->lifecycle_stage!=CatalogModelLifecycleStage::REGISTERED &&
             binding->lifecycle_stage!=CatalogModelLifecycleStage::ADOPTED)) continue;
        entries.emplace_back(core::Value::Object{
            {"capability_id",core::Value(model.capability_id)},{"model",version.ToValue()},
            {"selected",core::Value(models_by_capability_.at(model.capability_id)==version)},
            {"level",core::Value(task.extension_level)},{"entry",core::Value(task.entry)},
            {"inputs",core::op_detail::ToStringArray(task.ports)},
            {"parameters",core::op_detail::ToStringArray(task.inputs)},
            {"description",core::Value(task.description)},
            {"dependencies",core::common_detail::ToValueArray(model.dependencies)},
            {"format",core::Value(model.artifact_format)},{"binding",binding->binding_ref.ToValue()}});
    }
    return core::Value(std::move(entries));
}

std::vector<CommonServiceProfile> AgentExtensionWorkbench::ListServiceProfiles() const {
    std::vector<CommonServiceProfile> profiles = wb_.ListServiceProfiles();
    const auto id_schema = wb_.SchemaRefFor("TypedValue");
    const auto out_schema = wb_.SchemaRefFor("OperationResult");
    for (auto& prof : profiles) {
        for (const auto name : kExtensionToolNames) {
            CommonToolBinding tb;
            tb.name = std::string(name);
            tb.input_schema = id_schema;
            tb.output_schema = out_schema;
            if (name.starts_with("worldloom_list_") || name.starts_with("worldloom_get_") || name=="worldloom_check_compatibility") {
                tb.completion_scope = "read";
                tb.persistence = "recoverable";
            } else if (name == "worldloom_register_model") {
                tb.completion_scope = "model";
            } else if (name == "worldloom_submit_action" || name=="worldloom_advance_action") {
                tb.completion_scope = "action";
            } else if (name == "worldloom_request_model_task" ||
                       name=="worldloom_update_model_lease" || name=="worldloom_cancel_model_task" || name=="worldloom_reassign_model_task" ||
                       name == "worldloom_claim_model_task" ||
                       name == "worldloom_submit_model_result") {
                tb.completion_scope = "model_task";
            } else {
                tb.completion_scope = "extension";
            }
            tb.required_checks = {id_schema};
            prof.tools.push_back(std::move(tb));
        }
        for (const auto name : kPlatformMcpToolNames) {
            if (!external_bindings_.hosted_access && (name.ends_with("_application_binding") ||
                name.ends_with("_subscription") || name.ends_with("_control_change") ||
                name.ends_with("_control_intent") || name=="worldloom_list_subscriptions" ||
                name=="worldloom_get_control_binding" || name=="worldloom_list_control_bindings" ||
                name=="worldloom_list_control_intents" || name=="worldloom_list_application_bindings")) continue;
            if (!external_bindings_.hosted_execution && name=="worldloom_set_world_execution") continue;
            if (!external_bindings_.hosted_retention && name.ends_with("_data_retention")) continue;
            if (!external_bindings_.hosted_exchange && (name.ends_with("_world_connection") ||
                name.ends_with("_world_connections") || name.ends_with("_external_connections") ||
                name.ends_with("_connection_endpoints") || name.ends_with("_connection_operations") ||
                name.ends_with("_connection_operation") || name.ends_with("_external_connection") ||
                name.ends_with("_external_input") || name.ends_with("_external_operation"))) continue;
            CommonToolBinding tb;
            tb.name = std::string(name);
            tb.input_schema = id_schema;
            tb.output_schema = out_schema;
            const bool is_read =
                name.find("_list_") != std::string_view::npos ||
                name.find("_get_") != std::string_view::npos ||
                name.find("_query_") != std::string_view::npos ||
                name.find("_read_") != std::string_view::npos ||
                name.find("_evaluate_") != std::string_view::npos ||
                name.find("_explain_") != std::string_view::npos ||
                name.find("_resolve_") != std::string_view::npos ||
                name.find("_plan_") != std::string_view::npos;
            tb.completion_scope = is_read ? "read" : "operation";
            tb.persistence = is_read ? "recoverable" : "durable";
            tb.required_checks = {id_schema};
            prof.tools.push_back(std::move(tb));
        }
    }
    return profiles;
}

std::vector<ExtensionTaskRecord> AgentExtensionWorkbench::RegisteredModelSources() const {
    std::vector<ExtensionTaskRecord> sources;
    std::lock_guard<std::mutex> lock(mutex_);
    for (const auto& [_,task]:extension_tasks_) {
        if (task.stage!="registered" || (task.extension_level!="L3_MODEL" && task.extension_level!="L4_CORE_SEMANTICS") ||
            task.entry.empty() || (task.artifact_format!="worldloom_scalar" && (task.inputs.empty() ||
                (task.artifact_format!="wasm" && !integer_models_.contains(task.built_artifact_content_id)))) ||
            !task.built_artifact_ref || task.source_code.empty() ||
            task.tested_artifact_content_id.empty() || task.tested_artifact_content_id!=task.built_artifact_content_id ||
            task.built_artifact_ref->content_id!=task.built_artifact_content_id ||
            task.built_artifact_ref->version!=task.model_version || !HasPassingCases(task)) continue;
        const auto binding=exec_.GetModelExecutionBinding(*task.built_artifact_ref);
        if (binding && binding->artifact_content_id==task.built_artifact_content_id &&
            (binding->lifecycle_stage==CatalogModelLifecycleStage::REGISTERED ||
             binding->lifecycle_stage==CatalogModelLifecycleStage::ADOPTED)) {
            sources.push_back(task);
            if (const auto binary=integer_models_.find(task.built_artifact_content_id);binary!=integer_models_.end()) {
                sources.back().execution_key=binary->second->Binding();
                sources.back().compiled_binary_path.clear();
            }
        }
    }
    return sources;
}

std::optional<ExtensionTaskRecord> AgentExtensionWorkbench::GetExtensionTask(
        const core::CommonResourceRef& task_ref
    ) const {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto it = extension_tasks_.find(task_ref);
    if (it == extension_tasks_.end()) return std::nullopt;
    return it->second;
}

std::optional<RegisteredModelArtifact> AgentExtensionWorkbench::GetRegisteredModelForCapability(
        std::string_view capability_id
    ) const {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto it = models_by_capability_.find(std::string(capability_id));
    if (it == models_by_capability_.end()) return std::nullopt;
    return model_versions_.at(it->second);
}

std::optional<kernel::WorldSnapshot> AgentExtensionWorkbench::GetExtensionWorldSnapshot(
        const core::CommonResourceRef& world_ref
    ) const {
    return wb_.GetWorldKernelSnapshot(world_ref);
}

core::CommonToolResult AgentExtensionWorkbench::InvokeToolValue(
        std::string_view tool_name,
        const core::Value& arguments,
        const core::CommonPrincipalRef& principal,
        std::string_view now_timestamp,std::shared_ptr<std::atomic_bool> cancellation,TaskCall invocation) {
    if (tool_name == "worldloom_publish_world") {
        return InterceptPublishWorld(arguments, principal, now_timestamp);
    }
    if (tool_name == "worldloom_create_world") {
        return InterceptCreateWorld(arguments, principal, now_timestamp);
    }
    if (tool_name == "worldloom_query_world") {
        return InterceptQueryWorld(arguments, principal, now_timestamp);
    }
    if (!IsExtensionTool(tool_name) && !IsPlatformMcpTool(tool_name)) {
        return wb_.InvokeToolValue(tool_name, arguments, principal, now_timestamp);
    }

    const core::Value* cv = core::Member(arguments, "contract_version");
    const auto* cv_s = cv ? std::get_if<std::string>(&cv->data) : nullptr;
    if (!cv_s || *cv_s != "1") {
        return MakePreAcceptanceError(
            core::ServiceErrorCode::WL_PROTOCOL_UNSUPPORTED,
            "accept",
            "Unsupported or missing contract_version; expected '1'",
            {});
    }
    const core::Value* ctx_val = core::Member(arguments, "context");
    const core::Value* input_val = core::Member(arguments, "input");
    core::CommonRequestContext ctx;
    if (!ctx_val || !input_val || !core::CommonRequestContext::FromValue(*ctx_val, ctx)) {
        return MakePreAcceptanceError(
            core::ServiceErrorCode::WL_SCHEMA_INVALID, "accept", "Invalid RequestContext or missing input", {});
    }
    std::set<core::CommonResourceRef> seen_exp;
    for (const auto& exp : ctx.expected) {
        if (!seen_exp.insert(exp.resource).second) {
            return MakePreAcceptanceError(
                core::ServiceErrorCode::WL_SCHEMA_INVALID, "accept", "Duplicate target in context.expected", {exp.resource});
        }
    }

    if (!std::holds_alternative<core::Value::Object>(input_val->data) ||
        (ctx.service_profile!=wb_.ScalarProfileRef() && ctx.service_profile!=wb_.RelationsProfileRef()))
        return MakePreAcceptanceError(core::ServiceErrorCode::WL_SCHEMA_INVALID,"accept","Invalid tool input or profile",{});
    std::unique_lock<std::mutex> lock(mutex_);
    if (tool_name=="worldloom_list_provider_contracts" || tool_name=="worldloom_register_provider_contract" ||
        tool_name=="worldloom_set_provider_contract" || tool_name=="worldloom_review_model_result")
        return ProviderToolLocked(tool_name,principal,ctx,*input_val,now_timestamp,lock);
    if (tool_name=="worldloom_list_extensions" || tool_name=="worldloom_get_extension" ||
        tool_name=="worldloom_list_model_tasks" || tool_name=="worldloom_get_model_task")
        return HandleTaskDirectoryLocked(tool_name,principal,ctx,*input_val,now_timestamp);
    if (tool_name=="worldloom_update_model_lease" || tool_name=="worldloom_cancel_model_task" || tool_name=="worldloom_reassign_model_task")
        return HandleLeaseChangeLocked(tool_name,principal,ctx,*input_val,now_timestamp,lock);
    if (tool_name=="worldloom_update_extension" || tool_name=="worldloom_build_extension" ||
        tool_name=="worldloom_test_extension" || tool_name=="worldloom_register_model") {
        core::CommonResourceRef target;
        if (!core::common_detail::ReadStruct(*input_val,"extension_task",target))
            return MakePreAcceptanceError(core::ServiceErrorCode::WL_SCHEMA_INVALID,"accept","Expected extension_task",{});
        const auto record=extension_tasks_.find(target);
        if (record!=extension_tasks_.end()) {
            const auto& task=record->second;
            if (!MayUseExtensionLocked(task,principal,ctx.scope,now_timestamp,true))
                return MakePreAcceptanceError(core::ServiceErrorCode::WL_AUTH_DENIED,"accept","Extension not available in this scope",{target});
        }
    }
    if (tool_name == "worldloom_create_extension") {
        return HandleCreateExtensionLocked(principal, ctx, *input_val, now_timestamp);
    }
    if (tool_name == "worldloom_update_extension") {
        return HandleUpdateExtensionLocked(principal, ctx, *input_val, now_timestamp);
    }
    if (tool_name == "worldloom_build_extension") {
        return HandleBuildExtensionLocked(principal, ctx, *input_val, now_timestamp);
    }
    if (tool_name == "worldloom_test_extension") {
        return HandleTestExtensionLocked(principal, ctx, *input_val, now_timestamp);
    }
    if (tool_name == "worldloom_register_model") {
        return HandleRegisterModelLocked(principal, ctx, *input_val, now_timestamp);
    }
    if (tool_name == "worldloom_request_model_task") {
        return HandleRequestModelTaskLocked(principal, ctx, *input_val, now_timestamp,lock);
    }
    if (tool_name == "worldloom_claim_model_task") {
        return HandleClaimModelTaskLocked(principal, ctx, *input_val, now_timestamp,lock);
    }
    if (tool_name == "worldloom_submit_model_result") {
        return HandleSubmitModelResultLocked(principal,ctx,*input_val,now_timestamp,lock);
    }
    if (tool_name=="worldloom_submit_action" || tool_name=="worldloom_advance_action") {
        return HandleSubmitActionLocked(principal,ctx,*input_val,now_timestamp,lock,tool_name=="worldloom_advance_action");
    }
    if (tool_name == "worldloom_get_action_result") {
        return HandleGetActionResultLocked(principal,ctx,*input_val,now_timestamp,lock);
    }
    if (tool_name == "worldloom_check_compatibility") {
        return HandleCheckCompatibilityLocked(principal, ctx, *input_val, now_timestamp);
    }
    if (IsPlatformMcpTool(tool_name)) {
        return DispatchPlatformMcpToolLocked(tool_name,principal,ctx,*input_val,now_timestamp,lock,std::move(cancellation),invocation);
    }
    return MakePreAcceptanceError(core::ServiceErrorCode::WL_CAPABILITY_MISSING, "accept", "Unhandled tool", {});
}

bool AgentExtensionWorkbench::SaveToDirectory(const std::string& dir) const {
    if (!wb_.SaveToDirectory(dir)) return false;
    std::lock_guard<std::mutex> lock(mutex_);
    return SaveExtensionStateLocked(dir);
}

bool AgentExtensionWorkbench::LoadFromDirectory(const std::string& dir) {
    const std::string ext_path = (::worldloom::core::PlatformPath(dir) / "extensions.json").string();
    core::Value doc;
    if (!core::op_detail::ReadJsonFile(ext_path, doc)) return false;
    std::lock_guard<std::mutex> lock(mutex_);
    if (!executing_programs_.empty()) return false;
    ModelExecutionService bindings(exec_.Authority());
    AgentExtensionWorkbench loaded(wb_, bindings);
    loaded.external_bindings_.build_scalar=external_bindings_.build_scalar;
    if (!loaded.LoadExtensionStateFromValueLocked(doc) || !wb_.LoadFromDirectory(dir)) return false;
    exec_.TakeLoadedBindings(std::move(bindings));
    next_ext_seq_ = loaded.next_ext_seq_;
    next_mtask_seq_ = loaded.next_mtask_seq_;
    stored_world_sequence_ = loaded.stored_world_sequence_;
    extension_tasks_ = std::move(loaded.extension_tasks_);
    models_by_capability_ = std::move(loaded.models_by_capability_);
    model_versions_=std::move(loaded.model_versions_);
    scalar_versions_=std::move(loaded.scalar_versions_);
    wasm_modules_by_content_ = std::move(loaded.wasm_modules_by_content_);
    native_libs_by_content_ = std::move(loaded.native_libs_by_content_);
    integer_models_=std::move(loaded.integer_models_);
    for (const auto& [_,model]:integer_models_) InstalledCalculation::Publish(model);
    release_to_models_ = std::move(loaded.release_to_models_);
    model_tasks_ = std::move(loaded.model_tasks_);
    stored_world_payloads_ = std::move(loaded.stored_world_payloads_);
    action_results_ = std::move(loaded.action_results_);
    next_platform_seq_=loaded.next_platform_seq_;
    resource_revisions_=std::move(loaded.resource_revisions_);
    objectives_=std::move(loaded.objectives_);
    platform_tasks_=std::move(loaded.platform_tasks_);
    for (const auto& [ref,task]:platform_tasks_) {
        if (!task.execution_operation || (task.state!="paused" && task.state!="cancelled")) continue;
        (void)wb_.Operations().TransitionStatus(*task.execution_operation,core::OperationStatus::FAILED,std::nullopt,
            core::CommonServiceError::Make(core::ServiceErrorCode::WL_EXECUTION_FAILED,"execute",
                "宿主重新载入，执行在最近保存的步骤处停止",{ref}));
    }
    provider_contracts_=std::move(loaded.provider_contracts_);
    class_versions_=std::move(loaded.class_versions_);
    history_change_records_=std::move(loaded.history_change_records_);
    retention_records_=std::move(loaded.retention_records_);
    for (const auto& [_,model]:model_versions_) PublishArtifactCapability(model);
    return true;
}

bool AgentExtensionWorkbench::IsExtensionTool(std::string_view name) noexcept {
    for (const auto n : kExtensionToolNames) {
        if (n == name) return true;
    }
    return false;
}

bool AgentExtensionWorkbench::IsPlatformMcpTool(std::string_view name) noexcept {
    for (const auto n : kPlatformMcpToolNames) {
        if (n == name) return true;
    }
    return false;
}

core::CommonToolResult AgentExtensionWorkbench::MakePreAcceptanceError(
        core::ServiceErrorCode code,
        std::string phase,
        std::string reason,
        std::vector<core::CommonResourceRef> targets,
        std::vector<core::CommonRecoveryAction> recovery,
        std::optional<core::CommonTypedValue> details) {
    core::CommonToolResult res;
    res.error = core::CommonServiceError::Make(
        code, std::move(phase), std::move(reason), std::move(targets), std::move(recovery), std::move(details));
    return res;
}

core::CommonToolResult AgentExtensionWorkbench::InterceptPublishWorld(
        const core::Value& arguments,
        const core::CommonPrincipalRef& principal,
        std::string_view now_timestamp
    ) {
    auto res = wb_.InvokeToolValue("worldloom_publish_world", arguments, principal, now_timestamp);
    if (!res.Succeeded() || !res.data) return res;
    CommonWorldReleaseRecord rel;
    if (CommonWorldReleaseRecord::FromValue(res.data->value, rel)) {
        std::lock_guard<std::mutex> lock(mutex_);
        std::vector<core::CommonVersionRef> bound;
        for (const auto& dep:rel.dependencies)
            if (dep.role=="model" && model_versions_.contains(dep.reference)) bound.push_back(dep.reference);
        release_to_models_[rel.reference] = bound;
        for (const auto& mref : bound) {
            const auto found=model_versions_.find(mref);
            if (found==model_versions_.end()) continue;
            auto& releases=found->second.adopted_world_releases;
            if (std::find(releases.begin(),releases.end(),rel.reference)==releases.end()) releases.push_back(rel.reference);
        }
        res.data->value = rel.ToValue();
    }
    return res;
}

void AgentExtensionWorkbench::AdoptRelease(const CommonWorldReleaseRecord& release) {
    std::lock_guard guard(mutex_);
    for (const auto& dependency:release.dependencies) {
        if (dependency.role!="model") continue;
        const auto found=model_versions_.find(dependency.reference);
        if (found==model_versions_.end()) continue;
        (void)exec_.SetModelLifecycleStage(dependency.reference,CatalogModelLifecycleStage::ADOPTED);
        auto& adopted=found->second.adopted_world_releases;
        if (std::find(adopted.begin(),adopted.end(),release.reference)==adopted.end()) adopted.push_back(release.reference);
    }
}

core::CommonToolResult AgentExtensionWorkbench::InterceptCreateWorld(
        const core::Value& arguments,
        const core::CommonPrincipalRef& principal,
        std::string_view now_timestamp
    ) {
    auto res = wb_.InvokeToolValue("worldloom_create_world", arguments, principal, now_timestamp);
    if (!res.Succeeded() || !res.data) return res;
    CommonInstanceResult inst;
    if (!CommonInstanceResult::FromValue(res.data->value, inst)) return res;

    std::lock_guard<std::mutex> lock(mutex_);
    const auto models = release_to_models_.find(inst.release);
    if (models != release_to_models_.end()) {
        for (const auto& model : models->second)
            (void)exec_.SetModelLifecycleStage(model, CatalogModelLifecycleStage::ADOPTED);
    }
    return res;
}

core::CommonToolResult AgentExtensionWorkbench::InterceptQueryWorld(
        const core::Value& arguments,
        const core::CommonPrincipalRef& principal,
        std::string_view now_timestamp
    ) {
    auto res = wb_.InvokeToolValue("worldloom_query_world", arguments, principal, now_timestamp);
    if (!res.Succeeded() || !res.data) return res;
    CommonWorldQueryResult qres;
    if (!CommonWorldQueryResult::FromValue(res.data->value, qres)) return res;

    auto* fields = std::get_if<core::Value::Object>(&qres.answer.value.data);
    if (!fields) return res;
    const auto* view = std::get_if<std::string>(&qres.view.value.data);
    const bool author = view && *view == "author";
    if (!author) {
        std::erase_if(*fields, [](const auto& entry) {
            return entry.first == "release" || entry.first == "extension_source";
        });
    }
    std::lock_guard<std::mutex> lock(mutex_);
    if (author) {
        CommonWorldReleaseRecord release;
        if (core::common_detail::ReadStruct(qres.answer.value, "release", release)) {
            if (const auto it = release_to_models_.find(release.reference); it != release_to_models_.end())
                core::common_detail::PutField(*fields, "model_artifacts", core::common_detail::ToValueArray(it->second));
        }
    }
    core::common_detail::PutField(*fields, "world_time", qres.world_time.value);
    res.data->value = qres.ToValue();
    return res;
}

core::CommonToolResult AgentExtensionWorkbench::HandleCreateExtensionLocked(
        const core::CommonPrincipalRef& principal,
        const core::CommonRequestContext& ctx,
        const core::Value& input,
        std::string_view now_timestamp
    ) {
    std::string cap_id;
    if (!core::common_detail::ReadString(input, "capability_id", cap_id) || cap_id.empty()) {
        return MakePreAcceptanceError(
            core::ServiceErrorCode::WL_SCHEMA_INVALID, "accept", "create_extension requires capability_id", {});
    }
    ExtensionTaskRecord rec;
    if (!core::common_detail::ReadString(input,"extension_level",rec.extension_level) ||
        (rec.extension_level!="L3_MODEL" && rec.extension_level!="L4_CORE_SEMANTICS") ||
        !core::common_detail::ReadString(input,"toolchain",rec.toolchain) ||
        !core::common_detail::ReadString(input,"target_platform",rec.target_platform) ||
        !core::common_detail::ReadString(input,"abi_version",rec.abi_version) || rec.abi_version!="1" ||
        !core::common_detail::ReadString(input,"entry",rec.entry) || rec.entry.empty() || rec.entry.size()>96 ||
        !core::op_detail::ReadStringArray(input,"inputs",rec.inputs) ||
        (rec.inputs.empty() && rec.toolchain!="worldloom_scalar") || rec.inputs.size()>16)
        return MakePreAcceptanceError(core::ServiceErrorCode::WL_SCHEMA_INVALID,"accept",
            "Declare L3_MODEL or L4_CORE_SEMANTICS with toolchain, target_platform, abi_version, entry and inputs",{});
    const bool scalar=rec.toolchain=="worldloom_scalar" && rec.target_platform=="portable" &&
        rec.entry=="value" && external_bindings_.build_scalar;
    const bool portable=scalar || (rec.toolchain=="wasm_c_subset" && rec.target_platform=="wasm32");
    const bool native=rec.toolchain=="native_cxx" && rec.target_platform=="native_shared" &&
        rec.entry=="worldloom_ext_query_i64" && rec.inputs.size()==2;
    const bool worker=rec.toolchain=="worker_cxx" && rec.target_platform=="worker_process";
    if ((!portable && !native && !worker) || (rec.extension_level=="L4_CORE_SEMANTICS" && !portable))
        return MakePreAcceptanceError(core::ServiceErrorCode::WL_SCHEMA_INVALID,"accept","Unsupported execution contract",{});
    std::set<std::string> names;
    for (const auto& name:rec.inputs)
        if (name.empty() || name.size()>48 || (name.front()>='0' && name.front()<='9') ||
            name.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_")!=name.npos ||
            !names.insert(name).second)
            return MakePreAcceptanceError(core::ServiceErrorCode::WL_SCHEMA_INVALID,"accept","Specify unique input names",{});
    if (cap_id.size()>96 || cap_id.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789._-")!=cap_id.npos)
        return MakePreAcceptanceError(core::ServiceErrorCode::WL_SCHEMA_INVALID,"accept","Invalid capability identifier",{});
    if (!core::Member(input,"model_version"))
        return MakePreAcceptanceError(core::ServiceErrorCode::WL_SCHEMA_INVALID,"accept","Specify a model version",{});
    std::string version="1";
    if (core::Member(input,"model_version") &&
        (!core::common_detail::ReadString(input,"model_version",version) ||
         version.empty() || version.size()>64 ||
         version.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789._-+")!=version.npos))
        return MakePreAcceptanceError(core::ServiceErrorCode::WL_SCHEMA_INVALID,"accept","Invalid model_version",{});
    if (version.find_first_not_of("0123456789")==version.npos) {
        core::i64 ordinal{};
        if (!core::ParseJsonInteger(version,ordinal) || ordinal<1 || ordinal>2147483647 || version!=std::to_string(ordinal))
            return MakePreAcceptanceError(core::ServiceErrorCode::WL_SCHEMA_INVALID,"accept","Invalid numeric version",{});
    }
    rec.ports=rec.inputs;
    if (scalar) rec.artifact_format="worldloom_scalar";
    if (core::Member(input,"description") && (!core::common_detail::ReadString(input,"description",rec.description) ||
        !core::ValidUtf8(rec.description,512)))
        return MakePreAcceptanceError(core::ServiceErrorCode::WL_SCHEMA_INVALID,"accept","Invalid description",{});
    auto accepted = wb_.Operations().SubmitOrReplayMutation(
        "worldloom_create_extension", principal, ctx, input, wb_.Authorization(),
        "extension:develop", {ctx.scope.project}, now_timestamp);
    if (!accepted.Succeeded() || !accepted.operation ||
        accepted.operation->status != core::OperationStatus::QUEUED) {
        return accepted;
    }
    const auto op_ref = accepted.operation->operation;
    (void)wb_.Operations().TransitionStatus(op_ref, core::OperationStatus::RUNNING);

    ++next_ext_seq_;
    rec.task_ref = core::CommonResourceRef{wb_.Authority(), "extension_task", "ext-" + std::to_string(next_ext_seq_)};
    rec.capability_id = cap_id;
    rec.creator=principal;
    rec.scope=ctx.scope;
    rec.model_id=cap_id;
    rec.model_version=std::move(version);
    (void)core::common_detail::ReadOptStruct(input, "parent_task", rec.parent_task_ref);
    // The caller's parent_task is descriptive. Only the currently dispatched
    // step may link an extension workspace to a transferable program.
    if (ctx.parent_operation && ctx.business_key) {
        for (const auto& [id,job]:platform_tasks_) {
            if (job.run_parent!=ctx.parent_operation || job.run_key!=*ctx.business_key ||
                job.scope!=ctx.scope || job.Executor()!=principal || job.results.size()>=job.program.size() ||
                TaskProgram::Text(job.program[job.results.size()],"tool")!="worldloom_create_extension") continue;
            rec.work_order=id;
            break;
        }
    }
    (void)core::common_detail::ReadOptStruct(input, "target_draft", rec.target_draft);
    rec.workspace_ref = core::CommonResourceRef{wb_.Authority(), "workspace", "ws-" + rec.task_ref.id};
    rec.stage = "declared";

    extension_tasks_.insert_or_assign(rec.task_ref, rec);
    const core::CommonTypedValue data{wb_.SchemaRefFor("TypedValue"), rec.ToValue()};
    return StoreResultLocked(op_ref,rec.task_ref,data);
}

core::CommonToolResult AgentExtensionWorkbench::HandleUpdateExtensionLocked(
        const core::CommonPrincipalRef& principal,
        const core::CommonRequestContext& ctx,
        const core::Value& input,
        std::string_view now_timestamp
    ) {
    core::CommonResourceRef task_ref;
    std::string src;
    if (!core::common_detail::ReadStruct(input, "extension_task", task_ref) ||
        !core::common_detail::ReadString(input, "source_code", src)) {
        return MakePreAcceptanceError(
            core::ServiceErrorCode::WL_SCHEMA_INVALID, "accept", "Invalid update_extension input", {});
    }
    auto accepted = wb_.Operations().SubmitOrReplayMutation(
        "worldloom_update_extension", principal, ctx, input, wb_.Authorization(),
        "extension:develop", {task_ref}, now_timestamp);
    if (!accepted.Succeeded() || !accepted.operation ||
        accepted.operation->status != core::OperationStatus::QUEUED) {
        return accepted;
    }
    const auto op_ref = accepted.operation->operation;
    (void)wb_.Operations().TransitionStatus(op_ref, core::OperationStatus::RUNNING);

    auto it = extension_tasks_.find(task_ref);
    if (it == extension_tasks_.end()) {
        core::CommonToolResult fail;
        (void)wb_.Operations().TransitionStatus(
            op_ref, core::OperationStatus::REJECTED, std::nullopt,
            core::CommonServiceError::Make(
                core::ServiceErrorCode::WL_SCHEMA_INVALID, "execute", "Extension task not found", {task_ref}),
            std::nullopt, {}, &fail);
        return fail;
    }
    auto& rec = it->second;
    std::vector<core::CommonDependency> dependencies;
    if (rec.stage=="registered" || (core::Member(input,"dependencies") &&
        !core::common_detail::ReadArray(input,"dependencies",dependencies))) {
        core::CommonToolResult fail;
        (void)wb_.Operations().TransitionStatus(op_ref,core::OperationStatus::REJECTED,std::nullopt,
            core::CommonServiceError::Make(rec.stage=="registered" ? core::ServiceErrorCode::WL_CONTENT_CONFLICT :
                core::ServiceErrorCode::WL_SCHEMA_INVALID,"decide",
                rec.stage=="registered" ? "Registered sources are immutable. Create another version." : "Invalid dependencies",
                {task_ref}),std::nullopt,{},&fail);
        return fail;
    }
    ExtensionTaskRecord candidate=rec;
    if (core::Member(input,"dependencies")) candidate.dependencies=std::move(dependencies);
    ExtensionFlow graph;
    std::string reason;
    if (src.empty() || (candidate.toolchain=="wasm_c_subset" && src.size()>16384) ||
        (candidate.toolchain=="worldloom_scalar" && src.size()>1048576)) reason="Invalid source size";
    if (core::Member(input,"description") && (!core::common_detail::ReadString(input,"description",candidate.description) ||
        !core::ValidUtf8(candidate.description,512))) reason="Invalid model description";
    if (!reason.empty() || !BindFlowLocked(candidate,graph,reason)) {
        core::CommonToolResult fail;
        (void)wb_.Operations().TransitionStatus(op_ref,core::OperationStatus::REJECTED,std::nullopt,
            core::CommonServiceError::Make(core::ServiceErrorCode::WL_SCHEMA_INVALID,"decide",
                std::move(reason),{task_ref}),std::nullopt,{},&fail);
        return fail;
    }
    rec.ports=std::move(graph.ports);
    rec.dependencies=std::move(candidate.dependencies);
    rec.description=std::move(candidate.description);
    rec.source_code=std::move(src);
    rec.source_content_id = core::Sha256::HashPrefixedHex(rec.source_code + "|" + rec.capability_id);
    rec.built_artifact_ref.reset();
    rec.built_artifact_content_id.clear();
    rec.tested_artifact_content_id.clear();
    rec.test_inputs.clear();
    rec.compiled_wasm_hex.clear();
    rec.compiled_binary_path.clear();
    rec.stage = "updated";
    rec.diagnostics.clear();

    const core::CommonTypedValue data{wb_.SchemaRefFor("TypedValue"), rec.ToValue()};
    return StoreResultLocked(op_ref,rec.task_ref,data);
}

core::CommonToolResult AgentExtensionWorkbench::HandleBuildExtensionLocked(
        const core::CommonPrincipalRef& principal,
        const core::CommonRequestContext& ctx,
        const core::Value& input,
        std::string_view now_timestamp
    ) {
    core::CommonResourceRef task_ref;
    if (!core::common_detail::ReadStruct(input, "extension_task", task_ref)) {
        return MakePreAcceptanceError(
            core::ServiceErrorCode::WL_SCHEMA_INVALID, "accept", "Invalid build_extension input", {});
    }
    auto accepted = wb_.Operations().SubmitOrReplayMutation(
        "worldloom_build_extension", principal, ctx, input, wb_.Authorization(),
        "extension:build", {task_ref}, now_timestamp);
    if (!accepted.Succeeded() || !accepted.operation ||
        accepted.operation->status != core::OperationStatus::QUEUED) {
        return accepted;
    }
    const auto op_ref = accepted.operation->operation;
    (void)wb_.Operations().TransitionStatus(op_ref, core::OperationStatus::RUNNING);

    auto it = extension_tasks_.find(task_ref);
    if (it == extension_tasks_.end()) {
        core::CommonToolResult fail;
        (void)wb_.Operations().TransitionStatus(
            op_ref, core::OperationStatus::FAILED, std::nullopt,
            core::CommonServiceError::Make(
                core::ServiceErrorCode::WL_SCHEMA_INVALID, "execute", "Extension task not found", {task_ref}),
            std::nullopt, {}, &fail);
        return fail;
    }
    auto& rec = it->second;
    std::string expected;
    if (rec.stage=="registered" || rec.source_code.empty() ||
        (core::Member(input,"expected_source") && (!core::common_detail::ReadString(input,"expected_source",expected) ||
          expected.empty() || rec.ImplementationId()!=expected))) {
        core::CommonToolResult conflict;
        (void)wb_.Operations().TransitionStatus(op_ref,core::OperationStatus::REJECTED,std::nullopt,
            core::CommonServiceError::Make(core::ServiceErrorCode::WL_REVISION_CONFLICT,"decide",
                "请先保存实现，并使用当前未登记的源码、端口和依赖版本",{task_ref}),std::nullopt,{},&conflict);
        return conflict;
    }
    const bool is_native_shared = (rec.toolchain == "native_cxx" || rec.target_platform == "native_shared");
    const bool is_worker_exe = (rec.toolchain == "worker_cxx" || rec.target_platform == "worker_process");
    rec.tested_artifact_content_id.clear();
    rec.test_inputs.clear();

    std::string compiled_cid;
    std::vector<core::u8> wasm_bytes;
    if (rec.toolchain=="worldloom_scalar") {
        CompiledScalar compiled;
        std::string diagnostic;
        if (!BuildScalarLocked(rec,compiled,diagnostic)) {
            rec.stage="build_failed";
            rec.built_artifact_ref.reset();
            rec.built_artifact_content_id.clear();
            if (diagnostic.empty()) diagnostic="模型定义不能构成可移植的计算图";
            rec.diagnostics.push_back(diagnostic);
            core::CommonToolResult failed;
            (void)wb_.Operations().TransitionStatus(op_ref,core::OperationStatus::FAILED,std::nullopt,
                core::CommonServiceError::Make(core::ServiceErrorCode::WL_RULE_REJECTED,"execute",diagnostic,{task_ref}),
                std::nullopt,{},&failed);
            return failed;
        }
        rec.artifact_format="worldloom_scalar";
        rec.compiled_wasm_hex.clear();rec.compiled_binary_path.clear();
        compiled_cid=std::move(compiled.content_id);
    } else if (is_native_shared || is_worker_exe) {
        const std::string out_dir = ArtifactOutputDirLocked();
        const NativeCompiledArtifact art = is_native_shared
            ? NativeExtensionCompiler::CompileSharedLibrary(rec.source_code, out_dir, rec.model_id)
            : NativeExtensionCompiler::CompileWorkerExecutable(rec.source_code, out_dir, rec.model_id);
        if (!art.ok) {
            rec.stage = "build_failed";
            rec.built_artifact_ref.reset();
            rec.built_artifact_content_id.clear();
            rec.tested_artifact_content_id.clear();
            rec.compiled_wasm_hex.clear();
            rec.compiled_binary_path.clear();
            rec.diagnostics.push_back(art.diagnostics.empty()
                ? std::string("compile_error: native extension compilation failed")
                : art.diagnostics);
            core::CommonToolResult fail;
            (void)wb_.Operations().TransitionStatus(
                op_ref, core::OperationStatus::FAILED, std::nullopt,
                core::CommonServiceError::Make(
                    core::ServiceErrorCode::WL_RULE_REJECTED, "execute",
                    "Extension build failed; failure retained in task without modifying active worlds",
                    {task_ref}),
                std::nullopt, {}, &fail);
            return fail;
        }
        rec.artifact_format = art.format;
        rec.compiled_binary_path = art.output_path;
        rec.compiled_wasm_hex.clear();
        compiled_cid = art.content_id;
    } else {
        const WasmCompileResult wres = ExtensionWasmCompiler::CompileToWasm(rec.source_code);
        if (!wres.ok) {
            rec.stage = "build_failed";
            rec.built_artifact_ref.reset();
            rec.built_artifact_content_id.clear();
            rec.tested_artifact_content_id.clear();
            rec.compiled_wasm_hex.clear();
            rec.compiled_binary_path.clear();
            rec.diagnostics.push_back(wres.diagnostics.empty()
                ? std::string("compile_error: invalid extension source code")
                : wres.diagnostics);
            core::CommonToolResult fail;
            (void)wb_.Operations().TransitionStatus(
                op_ref, core::OperationStatus::FAILED, std::nullopt,
                core::CommonServiceError::Make(
                    core::ServiceErrorCode::WL_RULE_REJECTED, "execute",
                    "Extension build failed; failure retained in task without modifying active worlds",
                    {task_ref}),
                std::nullopt, {}, &fail);
            return fail;
        }
        rec.artifact_format = "wasm";
        rec.compiled_binary_path.clear();
        wasm_bytes.assign(wres.wasm_bytes.begin(), wres.wasm_bytes.end());
        rec.compiled_wasm_hex = ext_detail::EncodeHexBytes(wasm_bytes);
        compiled_cid = wres.content_id;
    }

    std::string art_cid;
    if (!ExtensionArtifactId(rec, compiled_cid, art_cid)) {
        core::CommonToolResult failed;
        (void)wb_.Operations().TransitionStatus(op_ref, core::OperationStatus::FAILED, std::nullopt,
            core::CommonServiceError::Make(core::ServiceErrorCode::WL_EXECUTION_FAILED, "execute",
                "Cannot identify built model artifact", {task_ref}), std::nullopt, {}, &failed);
        return failed;
    }
    rec.built_artifact_content_id = art_cid;
    rec.built_artifact_ref = core::CommonVersionRef{
        core::CommonResourceRef{wb_.Authority(), "model", rec.model_id},
        rec.model_version, art_cid};
    rec.stage = "built";

    const core::CommonTypedValue data{wb_.SchemaRefFor("TypedValue"), rec.ToValue()};
    return StoreResultLocked(op_ref,rec.task_ref,data,{*rec.built_artifact_ref});
}

core::CommonToolResult AgentExtensionWorkbench::HandleTestExtensionLocked(
        const core::CommonPrincipalRef& principal,
        const core::CommonRequestContext& ctx,
        const core::Value& input,
        std::string_view now_timestamp
    ) {
    core::CommonResourceRef task_ref;
    if (!core::common_detail::ReadStruct(input, "extension_task", task_ref)) {
        return MakePreAcceptanceError(
            core::ServiceErrorCode::WL_SCHEMA_INVALID, "accept", "Invalid test_extension input", {});
    }
    const auto source=extension_tasks_.find(task_ref);
    const bool scalar=source!=extension_tasks_.end() && source->second.toolchain=="worldloom_scalar";
    const core::Value::Array* scalar_cases=nullptr;
    std::vector<QueryCase> cases;
    if (const auto* submitted = core::Member(input, "tests")) {
        const auto* rows = std::get_if<core::Value::Array>(&submitted->data);
        if (!rows || rows->size() > 256)
            return MakePreAcceptanceError(core::ServiceErrorCode::WL_SCHEMA_INVALID, "accept",
                "tests must be an array of at most 256 cases", {task_ref});
        if (scalar) scalar_cases=rows;
        for (const auto& row : *rows) {
            const auto* fields = std::get_if<core::Value::Object>(&row.data);
            if (!fields || fields->size()!=2 ||
                (scalar ? !ScalarCase(source->second,row) : !ReadQueryCase(row,cases.emplace_back())))
                return MakePreAcceptanceError(core::ServiceErrorCode::WL_SCHEMA_INVALID,"accept",
                    scalar?"输入须匹配公开端口，预期值须为标量，语义谓词需布尔值":
                        "Each contract case requires one to sixteen integer arguments and an integer expected value",{task_ref});
        }
    }
    auto accepted = wb_.Operations().SubmitOrReplayMutation(
        "worldloom_test_extension", principal, ctx, input, wb_.Authorization(),
        "extension:test", {task_ref}, now_timestamp);
    if (!accepted.Succeeded() || !accepted.operation ||
        accepted.operation->status != core::OperationStatus::QUEUED) {
        return accepted;
    }
    const auto op_ref = accepted.operation->operation;
    (void)wb_.Operations().TransitionStatus(op_ref, core::OperationStatus::RUNNING);

    auto it = extension_tasks_.find(task_ref);
    if (it == extension_tasks_.end() ||
        (it->second.stage != "built" && it->second.stage != "loaded" &&
         it->second.stage != "tested" && it->second.stage != "test_failed") ||
        !it->second.built_artifact_ref.has_value()) {
        core::CommonToolResult fail;
        (void)wb_.Operations().TransitionStatus(
            op_ref, core::OperationStatus::FAILED, std::nullopt,
            core::CommonServiceError::Make(
                core::ServiceErrorCode::WL_RULE_REJECTED, "execute",
                "Extension must be built cleanly before running contract tests",
                {task_ref}),
            std::nullopt, {}, &fail);
        return fail;
    }
    auto& rec = it->second;
    core::CommonVersionRef pinned_artifact;
    if (core::Member(input,"expected_artifact") &&
        (!core::common_detail::ReadStruct(input,"expected_artifact",pinned_artifact) || rec.built_artifact_ref!=pinned_artifact)) {
        core::CommonToolResult conflict;
        (void)wb_.Operations().TransitionStatus(op_ref,core::OperationStatus::REJECTED,std::nullopt,
            core::CommonServiceError::Make(core::ServiceErrorCode::WL_REVISION_CONFLICT,"decide",
                "此版本的构建制品已改变",{task_ref}),std::nullopt,{},&conflict);
        return conflict;
    }
    rec.test_inputs.clear();
    rec.tested_artifact_content_id.clear();
    rec.diagnostics.clear();
    if (scalar) {
        const auto reject=[&](std::string text) {
            rec.stage="test_failed";
            rec.diagnostics.push_back(text);
            core::CommonToolResult fail;
            (void)wb_.Operations().TransitionStatus(op_ref,core::OperationStatus::FAILED,std::nullopt,
                core::CommonServiceError::Make(core::ServiceErrorCode::WL_RULE_REJECTED,"execute",text,{task_ref}),
                std::nullopt,{},&fail);
            return fail;
        };
        if (!scalar_cases || scalar_cases->empty()) return reject("请提供至少一项模型契约");
        CompiledScalar function;
        std::string reason,content;
        if (!BuildScalarLocked(rec,function,reason) || !ExtensionArtifactId(rec,function.content_id,content) ||
            content!=rec.built_artifact_content_id) return reject(reason.empty()?"当前模型与构建制品不一致":reason);
        for (const auto& row:*scalar_cases) {
            const auto& args=std::get<core::Value::Array>(core::Member(row,"args")->data);
            core::Value actual;
            const bool evaluated=function.evaluate(args,actual,reason);
            rec.test_inputs.push_back(row);
            if (evaluated) std::get<core::Value::Object>(rec.test_inputs.back().data).emplace_back("result",actual);
            if (!evaluated || actual!=*core::Member(row,"expected"))
                return reject("第 "+std::to_string(rec.test_inputs.size())+" 项计算 "+(evaluated?"结果不符合契约":reason));
        }
        rec.tested_artifact_content_id=rec.built_artifact_content_id;
        rec.stage="tested";
        return StoreResultLocked(op_ref,rec.task_ref,{wb_.SchemaRefFor("TypedValue"),rec.ToValue()},{*rec.built_artifact_ref});
    }
    std::shared_ptr<const WasmBytecodeModule> test_wasm;
    std::shared_ptr<DynamicLibraryHandle> test_lib;
    std::unique_ptr<ProcessWorkerSandboxHost> test_worker;
    if (rec.artifact_format == "native_shared") {
        test_lib = std::make_shared<DynamicLibraryHandle>();
        std::string lerr;
        if (!test_lib->Open(rec.compiled_binary_path, &lerr)) {
            rec.stage = "test_failed";
            rec.tested_artifact_content_id.clear();
            rec.diagnostics.push_back("contract_test_failed: failed loading native binary: " + lerr);
            core::CommonToolResult fail;
            (void)wb_.Operations().TransitionStatus(
                op_ref, core::OperationStatus::FAILED, std::nullopt,
                core::CommonServiceError::Make(
                    core::ServiceErrorCode::WL_RULE_REJECTED, "execute",
                    "Extension contract test failed loading native binary", {task_ref}),
                std::nullopt, {}, &fail);
            return fail;
        }
    } else if (rec.artifact_format == "worker_exe") {
        test_worker = std::make_unique<ProcessWorkerSandboxHost>();
        std::string werr;
        if (!test_worker->Start(rec.compiled_binary_path, {}, "", &werr)) {
            rec.stage = "test_failed";
            rec.tested_artifact_content_id.clear();
            rec.diagnostics.push_back("contract_test_failed: failed starting worker executable: " + werr);
            core::CommonToolResult fail;
            (void)wb_.Operations().TransitionStatus(
                op_ref, core::OperationStatus::FAILED, std::nullopt,
                core::CommonServiceError::Make(
                    core::ServiceErrorCode::WL_RULE_REJECTED, "execute",
                    "Extension contract test failed starting worker executable", {task_ref}),
                std::nullopt, {}, &fail);
            return fail;
        }
    } else {
        std::vector<core::u8> wbytes;
        auto decoded = std::make_shared<WasmBytecodeModule>();
        std::string wdiag;
        if (!ext_detail::DecodeHexBytes(rec.compiled_wasm_hex, wbytes) ||
            !WasmBytecodeModule::Decode(wbytes, *decoded, &wdiag)) {
            rec.stage = "test_failed";
            rec.tested_artifact_content_id.clear();
            rec.diagnostics.push_back("contract_test_failed: invalid Wasm module: " + wdiag);
            core::CommonToolResult fail;
            (void)wb_.Operations().TransitionStatus(
                op_ref, core::OperationStatus::FAILED, std::nullopt,
                core::CommonServiceError::Make(
                    core::ServiceErrorCode::WL_RULE_REJECTED, "execute",
                    "Extension contract test failed decoding Wasm module", {task_ref}),
                std::nullopt, {}, &fail);
            return fail;
        }
        test_wasm = std::move(decoded);
    }

    ExtensionFlow graph;
    std::string flow_error;
    if (!BindFlowLocked(rec,graph,flow_error) || graph.ports!=rec.ports || cases.empty()) {
        rec.stage="test_failed";
        if (flow_error.empty()) flow_error=cases.empty() ? "At least one contract case is required" : "Bound interface has changed";
        rec.diagnostics.push_back(flow_error);
        core::CommonToolResult fail;
        (void)wb_.Operations().TransitionStatus(op_ref,core::OperationStatus::FAILED,std::nullopt,
            core::CommonServiceError::Make(core::ServiceErrorCode::WL_RULE_REJECTED,"execute",flow_error,{task_ref}),
            std::nullopt,{},&fail);
        return fail;
    }
    rec.stage = "loaded";
    for (const auto& sample : cases) {
        std::int64_t result = 0;
        std::string exec_err;
        std::vector<std::int64_t> bound;
        const bool ready=PrepareInvocationLocked(graph,sample.arguments,bound,exec_err);
        if (rec.extension_level=="L4_CORE_SEMANTICS" && sample.expected!=0 && sample.expected!=1)
            exec_err="Semantic predicates must return 0 or 1";
        const bool exec_ok=ready && exec_err.empty() && ExecuteArtifactQueryLocked(
            rec.artifact_format,test_wasm.get(),test_lib.get(),test_worker.get(),rec.entry,bound,result,&exec_err);
        core::Value::Array observed;
        for (const auto arg:sample.arguments) observed.emplace_back(std::to_string(arg));
        core::Value::Object observation{
            {"args",core::Value(std::move(observed))},
            {"expected", core::Value{std::to_string(sample.expected)}},
        };
        if (!rec.dependencies.empty() && ready) {
            core::Value::Array resolved;
            for (const auto n:bound) resolved.emplace_back(std::to_string(n));
            observation.emplace_back("artifact_args",core::Value(std::move(resolved)));
        }
        if (exec_ok) observation.emplace_back("result", core::Value{std::to_string(result)});
        rec.test_inputs.emplace_back(std::move(observation));
        if (!exec_ok || result != sample.expected) {
            rec.stage = "test_failed";
            const auto reason = "Contract case " + std::to_string(rec.test_inputs.size()) + " failed: " +
                (exec_ok ? "expected " + std::to_string(sample.expected) + ", got " + std::to_string(result)
                         : exec_err.empty() ? "model execution failed" : exec_err);
            rec.diagnostics.push_back(reason);
            core::CommonToolResult fail;
            (void)wb_.Operations().TransitionStatus(
                op_ref, core::OperationStatus::FAILED, std::nullopt,
                core::CommonServiceError::Make(
                    core::ServiceErrorCode::WL_RULE_REJECTED, "execute", reason, {task_ref}),
                std::nullopt, {}, &fail);
            return fail;
        }
    }
    if (!cases.empty()) {
        rec.tested_artifact_content_id = rec.built_artifact_content_id;
        rec.stage = "tested";
    }

    const core::CommonTypedValue data{wb_.SchemaRefFor("TypedValue"), rec.ToValue()};
    return StoreResultLocked(op_ref,rec.task_ref,data,{*rec.built_artifact_ref});
}

core::CommonToolResult AgentExtensionWorkbench::HandleRegisterModelLocked(
        const core::CommonPrincipalRef& principal,
        const core::CommonRequestContext& ctx,
        const core::Value& input,
        std::string_view now_timestamp
    ) {
    core::CommonResourceRef task_ref;
    core::CommonVersionRef artifact_ref;
    std::string cap_id;
    if (!core::common_detail::ReadStruct(input, "extension_task", task_ref) ||
        !core::common_detail::ReadStruct(input, "artifact", artifact_ref) ||
        !core::common_detail::ReadString(input, "capability_id", cap_id)) {
        return MakePreAcceptanceError(
            core::ServiceErrorCode::WL_SCHEMA_INVALID, "accept", "Invalid register_model input", {});
    }
    auto accepted = wb_.Operations().SubmitOrReplayMutation(
        "worldloom_register_model", principal, ctx, input, wb_.Authorization(),
        "model:register", {task_ref, artifact_ref.resource}, now_timestamp);
    if (!accepted.Succeeded() || !accepted.operation ||
        accepted.operation->status != core::OperationStatus::QUEUED) {
        return accepted;
    }
    const auto op_ref = accepted.operation->operation;
    (void)wb_.Operations().TransitionStatus(op_ref, core::OperationStatus::RUNNING);

    auto it = extension_tasks_.find(task_ref);
    if (it == extension_tasks_.end() || it->second.stage != "tested" || !HasPassingCases(it->second)) {
        core::CommonToolResult fail;
        (void)wb_.Operations().TransitionStatus(
            op_ref, core::OperationStatus::REJECTED, std::nullopt,
            core::CommonServiceError::Make(
                core::ServiceErrorCode::WL_RULE_REJECTED, "decide",
                "Model registration rejected: extension task lacks passing build and verification",
                {task_ref}),
            std::nullopt, {}, &fail);
        return fail;
    }
    auto& task = it->second;
    if (!task.built_artifact_ref || *task.built_artifact_ref != artifact_ref || cap_id != task.capability_id ||
        artifact_ref.content_id != task.built_artifact_content_id ||
        artifact_ref.content_id != task.tested_artifact_content_id) {
        core::CommonToolResult conflict;
        (void)wb_.Operations().TransitionStatus(
            op_ref, core::OperationStatus::REJECTED, std::nullopt,
            core::CommonServiceError::Make(
                core::ServiceErrorCode::WL_CONTENT_CONFLICT, "decide",
                "Submitted model artifact content_id does not match verified build and test results",
                {task_ref, artifact_ref.resource}),
            std::nullopt, {}, &conflict);
        return conflict;
    }

    for (const auto& [_,prior] : extension_tasks_) {
        if (prior.stage!="registered" || prior.capability_id!=task.capability_id ||
            prior.model_version!=task.model_version || (prior.built_artifact_content_id==task.built_artifact_content_id &&
            prior.test_inputs==task.test_inputs && prior.description==task.description)) continue;
        core::CommonToolResult conflict;
        (void)wb_.Operations().TransitionStatus(op_ref,core::OperationStatus::REJECTED,std::nullopt,
            core::CommonServiceError::Make(core::ServiceErrorCode::WL_CONTENT_CONFLICT,"decide",
                "This capability version already identifies a different artifact or contract",
                {prior.task_ref,task_ref}),std::nullopt,{},&conflict);
        return conflict;
    }
    RegisteredModelArtifact mod;
    mod.model_ref = artifact_ref;
    mod.capability_id = cap_id;
    mod.extension_level = task.extension_level;
    mod.source_task_ref = task.task_ref;
    mod.source_content_id = task.source_content_id;
    mod.artifact_content_id = artifact_ref.content_id;
    mod.description = task.description;
    mod.dependencies = task.dependencies;
    mod.test_inputs = task.test_inputs;
    mod.test_passed = true;
    mod.artifact_format = task.artifact_format;
    mod.compiled_wasm_hex = task.compiled_wasm_hex;
    mod.compiled_binary_path = task.compiled_binary_path;

    const auto reject=[&](core::ServiceErrorCode code,std::string reason) {
        core::CommonToolResult result;
        (void)wb_.Operations().TransitionStatus(op_ref,core::OperationStatus::REJECTED,std::nullopt,
            core::CommonServiceError::Make(code,"decide",std::move(reason),{task_ref,artifact_ref.resource}),
            std::nullopt,{},&result);
        return result;
    };
    ExtensionFlow graph;
    std::string flow_error;
    if (!BindFlowLocked(task,graph,flow_error) || graph.ports!=task.ports)
        return reject(core::ServiceErrorCode::WL_CAPABILITY_MISSING,flow_error.empty() ? "Model interface changed" : flow_error);

    ExecutionBindingDeclaration exec_decl;
    exec_decl.binding_ref=core::CommonVersionRef{
        core::CommonResourceRef{wb_.Authority(),"execution_binding","bind-"+task.model_id},
        artifact_ref.version,artifact_ref.content_id};
    exec_decl.model_ref=artifact_ref;
    exec_decl.artifact_content_id=artifact_ref.content_id;
    exec_decl.execution_principal=principal;
    if (mod.artifact_format=="worldloom_scalar") {
        exec_decl.profile_kind=ExecutionProfileKind::PORTABLE_SCALAR;
        exec_decl.adapter_id="worldloom.scalar";
    } else if (mod.artifact_format=="wasm") {
        exec_decl.profile_kind=ExecutionProfileKind::WASM_SANDBOX;
        exec_decl.adapter_id="wasm.sandbox";
        exec_decl.provides_controlled_memory=true;
    } else if (mod.artifact_format=="worker_exe") {
        exec_decl.profile_kind=ExecutionProfileKind::WORKER_PROCESS;
        exec_decl.adapter_id="worker.process";
        exec_decl.provides_process_fault_isolation=true;
        exec_decl.provides_exit_detection_and_recovery=true;
    }
    if (const auto* value=core::Member(input,"execution_binding")) {
        ExecutionBindingDeclaration supplied;
        if (!ExecutionBindingDeclaration::FromValue(*value,supplied))
            return reject(core::ServiceErrorCode::WL_SCHEMA_INVALID,"Invalid execution_binding declaration");
        if (supplied.model_ref!=artifact_ref || supplied.artifact_content_id!=artifact_ref.content_id ||
            supplied.binding_ref.resource.authority!=wb_.Authority() || supplied.binding_ref.resource.kind!="execution_binding" ||
            supplied.binding_ref.resource.id.empty() || supplied.binding_ref.version.empty() || supplied.binding_ref.content_id.empty() ||
            supplied.execution_principal!=principal || supplied.profile_kind!=exec_decl.profile_kind ||
            supplied.adapter_id!=exec_decl.adapter_id || supplied.adapter_version!=exec_decl.adapter_version ||
            !supplied.provides_readonly_input || !supplied.provides_candidate_output ||
            (supplied.provides_controlled_memory && !exec_decl.provides_controlled_memory) ||
            (supplied.provides_process_fault_isolation && !exec_decl.provides_process_fault_isolation) ||
            (supplied.provides_exit_detection_and_recovery && !exec_decl.provides_exit_detection_and_recovery) ||
            !supplied.allowed_network_endpoints.empty() || !supplied.allowed_host_tools.empty() ||
            !supplied.allowed_world_views.empty() || !supplied.allowed_init_files.empty() ||
            !supplied.allowed_runtime_files.empty() || supplied.allow_provider_retention ||
            supplied.max_fuel_per_call==0 || supplied.max_memory_bytes==0 || supplied.timeout_ms==0)
            return reject(core::ServiceErrorCode::WL_RULE_REJECTED,"Binding conflicts with the artifact, execution identity or adapter");
        exec_decl=std::move(supplied);
    }
    exec_decl.lifecycle_stage=CatalogModelLifecycleStage::REGISTERED;
    const auto known=exec_.GetExecutionBindingDeclaration(exec_decl.binding_ref);
    const auto previous=exec_.GetModelExecutionBinding(artifact_ref);
    if ((known && *known!=exec_decl) || (previous && *previous!=exec_decl))
        return reject(core::ServiceErrorCode::WL_CONTENT_CONFLICT,"Execution binding or model version already exists with another contract");

    if (!InstallExecutableArtifactLocked(mod,&exec_decl)) {
        core::CommonToolResult failed;
        (void)wb_.Operations().TransitionStatus(op_ref, core::OperationStatus::FAILED, std::nullopt,
            core::CommonServiceError::Make(core::ServiceErrorCode::WL_CONTENT_CONFLICT, "execute",
                "Cannot load the verified model artifact", {artifact_ref.resource}), std::nullopt, {}, &failed);
        return failed;
    }
    models_by_capability_.insert_or_assign(cap_id,mod.model_ref);
    model_versions_.try_emplace(mod.model_ref,mod);
    task.stage = "registered";

    PublishArtifactCapability(mod);

    exec_.RegisterExecutionBinding(std::move(exec_decl));
    if (const auto binary=integer_models_.find(mod.artifact_content_id);binary!=integer_models_.end())
        InstalledCalculation::Publish(binary->second);

    const core::CommonTypedValue data{wb_.SchemaRefFor("TypedValue"), mod.ToValue()};
    const core::CommonResourceRef dec_ref{wb_.Authority(), "adoption_decision", "dec-" + op_ref.id};
    const auto directory = wb_.PersistenceDirectory();
    const auto saved = directory.empty() || (SaveExtensionStateLocked(directory) && wb_.SaveToDirectory(directory));
    return wb_.Operations().RecordAdoptionApplied(
        op_ref, dec_ref,
        {core::CommonSnapshotRef{artifact_ref.resource, artifact_ref.version}},
        {core::CommonResourceRef{wb_.Authority(), "model_receipt", "mrec-" + op_ref.id}},
        {artifact_ref}, data,
        {core::CommonPersistenceReceipt{
            core::CommonSnapshotRef{artifact_ref.resource, artifact_ref.version},
            wb_.DefaultStorageProfileRef(),
            directory.empty() ? core::PersistenceLevel::MEMORY : core::PersistenceLevel::DURABLE,
            saved ? core::PersistenceStatus::CONFIRMED : core::PersistenceStatus::FAILED,
            core::CommonResourceRef{wb_.Authority(), "persistence_receipt", "prec-" + op_ref.id}}});
}

bool AgentExtensionWorkbench::ComputeRegisteredLocked(ModelComputeTaskRecord& task,const core::CommonResourceRef& operation,
    core::Value& result,core::ServiceErrorCode& code,std::string& error) {
    code=core::ServiceErrorCode::WL_CAPABILITY_MISSING;
    const auto ref=task.model_ref;
    const auto model=model_versions_.find(ref);
    if (model==model_versions_.end() || !model->second.test_passed || !extension_tasks_.contains(model->second.source_task_ref)) {
        error="任务指定的计算制品已不可用";
        return false;
    }
    const auto& source=extension_tasks_.at(model->second.source_task_ref);
    const bool scalar=scalar_versions_.contains(ref);
    std::vector<std::int64_t> args;
    if (!scalar && !NamedArguments(source,task.input,args)) {
        code=core::ServiceErrorCode::WL_SCHEMA_INVALID;
        error="输入值与计算端口不匹配";
        return false;
    }
    EvaluationCharge meter(wb_.Budgets());
    code=core::ServiceErrorCode::WL_BUDGET_EXHAUSTED;
    if (!meter.Begin(task,operation,error)) return false;
    code=core::ServiceErrorCode::WL_EXECUTION_FAILED;
    bool success=false;
    if (scalar) success=CalculateScalarLocked(ref,task.input,result,error);
    else {
        std::int64_t value{};
        success=EvaluateModelI64Locked(ref,args,value);
        if (success) result=core::Value(std::to_string(value));
        else error="登记制品未能在此输入上完成计算";
    }
    if (!meter.Close(task)) {error="本次求值的计量状态待确定";return false;}
    return success;
}

bool AgentExtensionWorkbench::ProviderCanClaim(const ModelComputeTaskRecord& task,const core::CommonPrincipalRef& principal) const {
    if (task.provider && *task.provider!=principal) return false;
    if (task.model_ref.resource.kind!="provider_contract") return model_versions_.contains(task.model_ref);
    const auto found=provider_contracts_.find(task.model_ref);
    return found!=provider_contracts_.end() && found->second.enabled && task.scope && found->second.Covers(*task.scope) &&
        found->second.Allows(principal);
}

bool AgentExtensionWorkbench::MayUseExtensionLocked(const ExtensionTaskRecord& task,
    const core::CommonPrincipalRef& viewer,const core::CommonScope& area,std::string_view now,bool write) const {
    if (task.scope && *task.scope!=area) return false;
    const auto granted=[&](std::string_view action) {
        return wb_.Authorization().HasActiveGrant(viewer,action,area,now);
    };
    if (!wb_.Authorization().ProposalsOnly(viewer) && granted("world:publish")) return true;
    if (!task.work_order) return task.creator==viewer;
    const auto it=platform_tasks_.find(*task.work_order);
    if (it==platform_tasks_.end() || it->second.scope!=task.scope) return false;
    const auto& program=it->second;
    const bool owner=program.creator==viewer || task.creator==viewer;
    if (program.state=="completed" || program.state=="cancelled") return owner;
    if (!write && owner) return true;
    if (program.Executor()!=viewer || (write && program.nominee)) return false;
    if (task.creator==viewer) return true;
    return granted("task:manage") && granted("operation:read") && granted("extension:develop") &&
        (!area.instance || granted("world:query"));
}

std::vector<core::CommonScope> AgentExtensionWorkbench::AssignedTaskScopes(
    const core::CommonPrincipalRef& viewer,std::string_view now) const {
    std::lock_guard guard(mutex_);
    std::vector<core::CommonScope> scopes;
    const auto time=ServiceTick();
    for (const auto& [id,task]:model_tasks_) {
        (void)id;
        if (!task.scope || !task.scope->instance ||
            std::find(scopes.begin(),scopes.end(),*task.scope)!=scopes.end()) continue;
        const auto active=[&](std::string_view action) {
            return wb_.Authorization().HasActiveGrant(viewer,action,*task.scope,now);
        };
        const bool expired=Expired(task,time);
        const bool requester=task.requester==viewer && active("model_task:request");
        const bool provider=(task.claimed_by==viewer && !expired) ||
            ((task.status=="open" || expired) && ProviderCanClaim(task,viewer));
        if (requester || (provider && active("model_task:claim"))) scopes.push_back(*task.scope);
    }
    const auto missing=[&](const core::CommonScope& scope) {
        return scope.instance && std::find(scopes.begin(),scopes.end(),scope)==scopes.end();
    };
    for (const auto& [_,task]:extension_tasks_) {
        if (!task.scope || !missing(*task.scope)) continue;
        const auto& area=*task.scope;
        if (wb_.Authorization().HasActiveGrant(viewer,"extension:develop",area,now) &&
            MayUseExtensionLocked(task,viewer,area,now,false)) scopes.push_back(area);
    }
    for (const auto& [_,contract]:provider_contracts_) {
        const auto& area=contract.scope;
        if (!missing(area) || !wb_.Authorization().HasActiveGrant(viewer,"capability:list",area,now)) continue;
        if (wb_.Authorization().HasActiveGrant(viewer,"model:register",area,now) ||
            wb_.Authorization().HasActiveGrant(viewer,"model_task:request",area,now) ||
            (contract.Allows(viewer) && wb_.Authorization().HasActiveGrant(viewer,"model_task:claim",area,now)))
            scopes.push_back(area);
    }
    return scopes;
}

bool AgentExtensionWorkbench::TaskInputsCurrent(const ModelComputeTaskRecord& task,std::unique_lock<std::mutex>& lock) {
    const auto grant_time=core::CurrentIso8601Utc();
    if (!task.requester || !task.scope || !ReadingGrant(task,wb_.Authorization(),grant_time)) return false;
    const auto boundary=task.world_boundary;
    const auto scope=*task.scope;
    const auto owner=*task.requester;
    if (!task.readings || boundary.resource.kind!="world")
        return TaskBoundaryCurrent(boundary,scope,owner,lock);
    const auto observe=external_bindings_.objective_snapshot;
    if (!observe) return false;
    const auto sources=*task.readings;
    const auto author=TaskProgram::Text(sources,"view")=="author";
    const auto* bindings=core::Member(sources,"ports");
    if (!bindings || !std::holds_alternative<core::Value::Object>(bindings->data)) return false;
    core::Value::Object previous;
    for (const auto& [name,_]:std::get<core::Value::Object>(bindings->data)) {
        const auto* input=core::Member(task.input,name);
        if (!input) return false;
        previous.emplace_back(name,*input);
    }
    std::optional<kernel::WorldSnapshot> current;
    lock.unlock();
    try {current=observe(boundary.resource,scope,owner,author);}
    catch (...) {lock.lock();return false;}
    lock.lock();
    if (!current || core::FormatRevisionU64(current->revision)!=boundary.revision) return false;
    core::Value visible(core::Value::Object{});
    std::string issue;
    return BindReadings(sources,*current,boundary.revision,visible,issue) && visible==core::Value(std::move(previous));
}

bool AgentExtensionWorkbench::TaskBoundaryCurrent(const core::CommonSnapshotRef& boundary,
    const core::CommonScope& scope,core::CommonPrincipalRef requester,std::unique_lock<std::mutex>& lock) {
    if (boundary.resource.authority!=wb_.Authority()) return false;
    if (boundary.resource.kind=="world_definition") {
        const auto matches=external_bindings_.authored_boundary;
        if (!scope.instance || !scope.branch || !scope.world || !matches) return false;
        bool current{};
        lock.unlock();
        try {current=matches(requester,boundary,scope);}
        catch (...) {lock.lock();return false;}
        lock.lock();
        return current;
    }
    if (boundary.resource.kind=="world_draft") {
        const auto head=wb_.GetStoredDraft(boundary.resource);
        return !scope.instance && !scope.branch && !scope.world && head && head->draft==boundary &&
            !core::Member(head->content.value,"instance_edits");
    }
    if (boundary.resource.kind!="world" || (scope.world && *scope.world!=boundary.resource)) return false;
    std::optional<kernel::WorldSnapshot> current;
    if (const auto resolve=external_bindings_.hosted_snapshot) {
        lock.unlock();
        try {current=resolve(boundary.resource,scope);}
        catch (...) {lock.lock();return false;}
        lock.lock();
    }
    if (!current && !scope.instance && !scope.branch) current=wb_.GetWorldKernelSnapshot(boundary.resource);
    return current && core::FormatRevisionU64(current->revision)==boundary.revision;
}

core::CommonToolResult AgentExtensionWorkbench::ProviderToolLocked(std::string_view name,
    const core::CommonPrincipalRef& principal,const core::CommonRequestContext& ctx,
    const core::Value& input,std::string_view now,std::unique_lock<std::mutex>& lock) {
    using namespace core;
    const bool manage=wb_.Authorization().HasActiveGrant(principal,"model:register",ctx.scope,now);
    const auto invalid=[&](std::string reason){
        return MakePreAcceptanceError(ServiceErrorCode::WL_SCHEMA_INVALID,"accept",std::move(reason),{ctx.scope.project});
    };
    if (name=="worldloom_list_provider_contracts") {
        const bool request=wb_.Authorization().HasActiveGrant(principal,"model_task:request",ctx.scope,now);
        const bool claim=wb_.Authorization().HasActiveGrant(principal,"model_task:claim",ctx.scope,now);
        if (!wb_.Authorization().HasActiveGrant(principal,"capability:list",ctx.scope,now) || (!manage && !claim && !request))
            return MakePreAcceptanceError(ServiceErrorCode::WL_AUTH_DENIED,"read","当前身份不能读取提供者契约",{});
        std::string cursor,capability,category;
        u64 limit=64;
        if ((Member(input,"limit") && (!ReadIdentifier(input,"limit",limit) || !limit || limit>256)) ||
            (Member(input,"cursor") && !common_detail::ReadString(input,"cursor",cursor)) ||
            (Member(input,"task_category") && !common_detail::ReadString(input,"task_category",category)) ||
            (Member(input,"capability_id") && !common_detail::ReadString(input,"capability_id",capability)))
            return invalid("请指定正确的提供者目录条件");
        Value::Array items;
        bool after=cursor.empty(),more=false;
        std::string last;
        for (const auto& [ref,entry]:provider_contracts_) {
            if (!entry.Covers(ctx.scope) || (ref.resource.id!=capability && !capability.empty()) ||
                (!category.empty() && entry.category!=category) || (!manage && !request && !entry.Allows(principal))) continue;
            if (!after) {after=ref.content_id==cursor;continue;}
            if (items.size()>=limit) {more=true;break;}
            auto item=entry.ToValue();
            auto& fields=std::get<Value::Object>(item.data);
            fields.emplace_back("can_manage",Value(manage && entry.scope==ctx.scope && entry.owner==principal));
            fields.emplace_back("can_claim",Value(entry.enabled && claim && entry.Allows(principal)));
            if (!manage && !request) std::erase_if(fields,[](const auto& pair){return pair.first=="providers";});
            items.push_back(std::move(item));
            last=ref.content_id;
        }
        if (!after) return invalid("提供者目录游标不属于当前范围");
        Value::Object page{{"items",Value(std::move(items))}};
        if (more) page.emplace_back("next_cursor",Value(last));
        CommonToolResult reply;
        reply.data=CommonTypedValue{wb_.SchemaRefFor("TypedValue"),Value(std::move(page))};
        return reply;
    }
    const bool review=name=="worldloom_review_model_result";
    const bool create=name=="worldloom_register_provider_contract";
    CommonResourceRef target=ctx.scope.project;
    CommonVersionRef contract;
    ProviderContract declared;
    std::string problem;
    if (review) {
        if (!common_detail::ReadStruct(input,"model_task",target)) return invalid("需要计算任务引用");
    } else {
        if (!manage || wb_.Authorization().ProposalsOnly(principal))
            return MakePreAcceptanceError(ServiceErrorCode::WL_AUTH_DENIED,"accept","提供者契约由获授权的作者管理",{target});
        if (create) {
            if (!declared.Declare(principal,ctx.scope,input,problem)) return invalid(problem);
            contract=declared.reference;
        } else if (!common_detail::ReadStruct(input,"model",contract)) return invalid("需要确切的提供者契约版本");
        target=contract.resource;
    }
    auto accepted=wb_.Operations().SubmitOrReplayMutation(std::string(name),principal,ctx,input,wb_.Authorization(),
        review ? "model_task:request" : "model:register",{target},now);
    if (!accepted.Succeeded() || !accepted.operation || accepted.operation->status!=OperationStatus::QUEUED) return accepted;
    const auto operation=accepted.operation->operation;
    (void)wb_.Operations().TransitionStatus(operation,OperationStatus::RUNNING);
    const auto reject=[&](ServiceErrorCode code,std::string reason) {
        CommonToolResult result;
        (void)wb_.Operations().TransitionStatus(operation,OperationStatus::REJECTED,std::nullopt,
            CommonServiceError::Make(code,"decide",std::move(reason),{target}),std::nullopt,{},&result);
        return result;
    };
    if (review) {
        const auto decision=TaskProgram::Text(input,"decision");
        const auto note=TaskProgram::Text(input,"note");
        const auto candidate=TaskProgram::Text(input,"candidate_id");
        if ((decision!="accept" && decision!="revise" && decision!="reject") || !ValidUtf8(note,2048) ||
            (decision=="revise" && note.empty()) || candidate.empty())
            return reject(ServiceErrorCode::WL_SCHEMA_INVALID,"请选择候选和处理方式，退回修订时请说明原因");
        const auto current=[&]() -> ModelComputeTaskRecord* {
            auto it=model_tasks_.find(target);
            if (it==model_tasks_.end() || it->second.scope!=ctx.scope || it->second.requester!=principal ||
                it->second.status!="submitted" || it->second.candidate_id!=candidate || !it->second.candidate) return nullptr;
            return &it->second;
        };
        const auto* offered=current();
        if (!offered) return reject(ServiceErrorCode::WL_REVISION_CONFLICT,"当前没有可处理的匹配候选");
        const auto boundary=offered->world_boundary;
        if (!wb_.Authorization().HasActiveGrant(principal,boundary.resource.kind=="world_draft" ? "draft:read" :
                "world:query",ctx.scope,now)) return reject(ServiceErrorCode::WL_AUTH_DENIED,"当前身份不能审核这个来源");
        if (decision=="accept" && !TaskInputsCurrent(*offered,lock))
            return reject(ServiceErrorCode::WL_REVISION_CONFLICT,"候选所依据的修订已变化");
        auto* task=current();
        if (!task) return reject(ServiceErrorCode::WL_REVISION_CONFLICT,"该候选已由其他请求处理");
        const auto provider=provider_contracts_.find(task->model_ref);
        if (decision=="accept" && (provider==provider_contracts_.end() || !provider->second.enabled ||
            !task->claimed_by || !provider->second.Allows(*task->claimed_by)))
            return reject(ServiceErrorCode::WL_AUTH_DENIED,"候选所依赖的提供者授权已变化");
        if (decision=="accept") {
            if (!adoption::Permit(wb_.Policies(),wb_.Authorization(),principal,ctx.scope,
                    "model_result",candidate,now,problem)) return reject(ServiceErrorCode::WL_RULE_REJECTED,problem);
        } else if (!adoption::Retire(wb_.Policies(),ctx.scope,"model_result",candidate))
            return reject(ServiceErrorCode::WL_REVISION_CONFLICT,"候选正在决定，暂时不能修改");
        task->review_note=note;
        if (decision=="accept") {
            task->status="completed";
            task->adopted=true;
            task->adopted_result=std::move(task->candidate);
        } else if (decision=="revise") {
            task->status="open";
            task->candidate_id.clear();
            task->claimed_by.reset();
        } else task->status="rejected";
        task->candidate.reset();
        auto response=StoreResultLocked(operation,target,{wb_.SchemaRefFor("TypedValue"),task->ToValue()},
            {task->model_ref},{task->world_boundary},"provider_review");
        if (response.Succeeded() && decision!="revise") QueueReadyProgramsLocked();
        return response;
    }
    if (create) {
        for (const auto& [key,entry]:provider_contracts_) {
            if (key.resource==contract.resource && key.version==contract.version && entry.scope==ctx.scope)
                return reject(ServiceErrorCode::WL_CONTENT_CONFLICT,"同一范围已经登记该版本，请指定新版本");
        }
        provider_contracts_.emplace(contract,std::move(declared));
    } else {
        const auto selected=provider_contracts_.find(contract);
        if (selected==provider_contracts_.end() || selected->second.owner!=principal || selected->second.scope!=ctx.scope)
            return reject(ServiceErrorCode::WL_AUTH_DENIED,"请由登记人在原范围调整该契约");
        auto& entry=selected->second;
        u64 expected{};
        bool enabled{};
        if (!ReadIdentifier(input,"expected_revision",expected) || expected!=entry.revision ||
            !common_detail::ReadBool(input,"enabled",enabled) || enabled==entry.enabled ||
            expected==(std::numeric_limits<u64>::max)()) return reject(ServiceErrorCode::WL_REVISION_CONFLICT,
                "契约修订或启用状态已改变");
        entry.enabled=enabled;
        ++entry.revision;
        if (!enabled) for (auto& [_,task]:model_tasks_) if (task.model_ref==contract && task.status=="claimed") {
            task.status="open";
            auto& revision=resource_revisions_[task.task_ref];
            if (revision!=(std::numeric_limits<u64>::max)()) ++revision;
            task.active_lease_token.clear();
            task.lease_expires_at_tick=0;
            task.claimed_by.reset();
        }
    }
    return StoreResultLocked(operation,target,{wb_.SchemaRefFor("TypedValue"),provider_contracts_.at(contract).ToValue()},
        {contract},{},"provider_contract_receipt");
}

core::CommonToolResult AgentExtensionWorkbench::HandleTaskDirectoryLocked(std::string_view name,
        const core::CommonPrincipalRef& principal,const core::CommonRequestContext& ctx,
        const core::Value& input,std::string_view now_timestamp) {
    using namespace core;
    const auto allowed=[&](std::string_view permission) {
        return wb_.Authorization().HasActiveGrant(principal,permission,ctx.scope,now_timestamp);
    };
    const bool extension=name=="worldloom_list_extensions" || name=="worldloom_get_extension";
    const bool detail=name=="worldloom_get_extension" || name=="worldloom_get_model_task";
    const bool claim=allowed("model_task:claim");
    const auto deny=[&] {return MakePreAcceptanceError(ServiceErrorCode::WL_AUTH_DENIED,"read",
        "Task is not available for the current identity and scope",{});};
    const auto invalid=[&] {return MakePreAcceptanceError(ServiceErrorCode::WL_SCHEMA_INVALID,"read",
        "Specify a task reference or a page with a valid filter and limit",{});};
    const auto result=[&](Value body){
        CommonToolResult reply;
        reply.data=CommonTypedValue{wb_.SchemaRefFor("TypedValue"),std::move(body)};
        return reply;
    };
    if (extension ? !allowed("extension:develop") : (!claim && !allowed("model_task:request")))
        return deny();
    CommonResourceRef selected;
    std::string cursor,capability,state;
    std::uint64_t limit=50;
    if ((detail && !common_detail::ReadStruct(input,extension?"extension_task":"model_task",selected)) ||
        (Member(input,"cursor") && !common_detail::ReadString(input,"cursor",cursor)) ||
        (Member(input,"status") && !common_detail::ReadString(input,"status",state)) ||
        (Member(input,"capability_id") && !common_detail::ReadString(input,"capability_id",capability)) ||
        (Member(input,"limit") && (!ReadIdentifier(input,"limit",limit) || !limit || limit>256))) return invalid();
    Value::Array items;
    std::string last;
    bool more=false;
    const auto tick=ServiceTick();
    if (extension) {
        for (const auto& [ref,task]:extension_tasks_) {
            if (!MayUseExtensionLocked(task,principal,ctx.scope,now_timestamp,false) ||
                (detail ? selected!=ref : ref.id<=cursor) || (!capability.empty() && task.capability_id!=capability) ||
                (!state.empty() && task.stage!=state)) continue;
            if (detail) {
                auto body=task.ToValue();
                std::get<Value::Object>(body.data).emplace_back("workspace_writable",
                    Value(MayUseExtensionLocked(task,principal,ctx.scope,now_timestamp,true)));
                std::erase_if(std::get<Value::Object>(body.data),[](const auto& entry) {
                    return entry.first=="compiled_binary_path" || entry.first=="compiled_wasm_hex";
                });
                return result(std::move(body));
            }
            if (items.size()>=limit) {more=true;break;}
            items.emplace_back(Value::Object{{"task_ref",ref.ToValue()},{"capability_id",Value(task.capability_id)},
                {"status",Value(task.stage)},{"level",Value(task.extension_level)},{"version",Value(task.model_version)},
                {"entry",Value(task.entry)},{"inputs",op_detail::ToStringArray(task.ports)},{"description",Value(task.description)},
                {"source_content_id",Value(task.source_content_id)},{"artifact_content_id",Value(task.built_artifact_content_id)},
                {"tested_content_id",Value(task.tested_artifact_content_id)},{"dependencies",common_detail::ToValueArray(task.dependencies)}});
            auto& summary=std::get<Value::Object>(items.back().data);
            summary.emplace_back("workspace_writable",Value(MayUseExtensionLocked(task,principal,ctx.scope,now_timestamp,true)));
            if (task.work_order) summary.emplace_back("work_order",task.work_order->ToValue());
            summary.emplace_back("implementation_id",Value(task.ImplementationId()));
            last=ref.id;
        }
    } else {
        for (const auto& [ref,task]:model_tasks_) {
            if (task.scope!=ctx.scope || (detail ? ref!=selected : ref.id<=cursor) ||
                (!capability.empty() && capability!=task.capability_id)) continue;
            if (!ReadingGrant(task,wb_.Authorization(),now_timestamp)) continue;
            const bool mine=task.requester==principal && allowed("model_task:request");
            const bool expired=Expired(task,tick);
            const auto status=expired ? std::string("open") : task.status;
            const bool holder=task.claimed_by==principal && !expired && claim;
            const bool eligible=claim && allowed("model_task:submit") && status=="open" && ProviderCanClaim(task,principal);
            if (!state.empty() && state!=status) continue;
            if (!mine && !holder && !eligible) continue;
            auto view=TaskView(task,detail && (mine || holder),tick);
            auto& identity=std::get<Value::Object>(view.data);
            if (const auto model=model_versions_.find(task.model_ref);model!=model_versions_.end())
                identity.emplace_back("format",Value(model->second.artifact_format));
            const auto current=resource_revisions_.find(ref);
            if (current!=resource_revisions_.end()) identity.emplace_back("revision",Value(FormatRevisionU64(current->second)));
            if (mine && detail) {
                if (task.readings) identity.emplace_back("readings",*task.readings);
                if (task.provider) identity.emplace_back("assigned_provider",task.provider->ToValue());
                if (task.execution=="leased" && (status=="open" || status=="claimed") && current!=resource_revisions_.end()) {
                    Value::Array eligible_providers;
                    auto offered=task;
                    offered.provider.reset();
                    const auto& auth=wb_.Authorization();
                    for (const auto& person:auth.AuthorizedSubjects("model_task:claim",ctx.scope,now_timestamp)) {
                        if (auth.HasActiveGrant(person,"model_task:submit",ctx.scope,now_timestamp) && ProviderCanClaim(offered,person))
                            eligible_providers.push_back(person.ToValue());
                    }
                    identity.emplace_back("eligible_providers",Value(std::move(eligible_providers)));
                }
            }
            identity.emplace_back("requester_is_caller",Value(mine));
            identity.emplace_back("held_by_caller",Value(holder && status=="claimed"));
            identity.emplace_back("can_claim",Value(eligible));
            if (detail) return result(std::move(view));
            if (items.size()>=limit) {more=true;break;}
            items.emplace_back(std::move(view));
            last=ref.id;
        }
    }
    if (detail) return deny();
    Value::Object output{{"items",Value(std::move(items))}};
    if (more) output.emplace_back("next_cursor",Value(last));
    return result(Value(std::move(output)));
}

core::CommonToolResult AgentExtensionWorkbench::HandleLeaseChangeLocked(std::string_view name,
        const core::CommonPrincipalRef& principal,const core::CommonRequestContext& ctx,
        const core::Value& input,std::string_view now_timestamp,std::unique_lock<std::mutex>& lock) {
    using namespace core;
    const bool cancel=name=="worldloom_cancel_model_task";
    const bool assign=name=="worldloom_reassign_model_task";
    const bool owner=cancel || assign;
    std::uint64_t expected{};
    std::optional<CommonPrincipalRef> replacement;
    bool open{};
    if (assign && (!ReadIdentifier(input,"expected_revision",expected) || !expected ||
        !common_detail::ReadOptStruct(input,"provider",replacement) ||
        (Member(input,"open") && !common_detail::ReadBool(input,"open",open)) || open==replacement.has_value() ||
        (replacement && (replacement->authority!=wb_.Authority() || replacement->subject.empty()))))
        return MakePreAcceptanceError(ServiceErrorCode::WL_SCHEMA_INVALID,"accept","改派需要任务修订以及指定提供者或明确开放领取",{});
    CommonResourceRef ref;
    std::string command,token;
    std::uint64_t duration{};
    auto tick=ServiceTick();
    if (!common_detail::ReadStruct(input,"model_task",ref) || (!owner &&
        (!common_detail::ReadString(input,"command",command) || (command!="renew" && command!="release") ||
         !common_detail::ReadString(input,"lease_token",token) || token.empty() ||
         (command=="renew" && (!ReadIdentifier(input,"lease_seconds",duration) || !duration ||
                               duration>(std::numeric_limits<std::uint64_t>::max)()-tick)))))
        return MakePreAcceptanceError(ServiceErrorCode::WL_SCHEMA_INVALID,"accept","Invalid model task or lease change",{});
    auto accepted=wb_.Operations().SubmitOrReplayMutation(std::string(name),principal,ctx,input,wb_.Authorization(),
        owner ? "model_task:request" : "model_task:claim",{ref},now_timestamp);
    if (!accepted.Succeeded() || !accepted.operation || accepted.operation->status!=OperationStatus::QUEUED) return accepted;
    const auto op=accepted.operation->operation;
    (void)wb_.Operations().TransitionStatus(op,OperationStatus::RUNNING);
    const auto reject=[&](ServiceErrorCode code,std::string message) {
        CommonToolResult response;
        (void)wb_.Operations().TransitionStatus(op,OperationStatus::REJECTED,std::nullopt,
            CommonServiceError::Make(code,"decide",std::move(message),{ref}),std::nullopt,{},&response);
        return response;
    };
    auto found=model_tasks_.find(ref);
    if (found==model_tasks_.end() || found->second.scope!=ctx.scope)
        return reject(ServiceErrorCode::WL_AUTH_DENIED,"Task not available");
    if ((assign || command=="renew") && found->second.readings &&
        (owner?found->second.requester==principal:found->second.claimed_by==principal)) {
        const auto boundary=found->second.world_boundary;
        if (!TaskInputsCurrent(found->second,lock) || (found=model_tasks_.find(ref))==model_tasks_.end() ||
            found->second.scope!=ctx.scope || found->second.world_boundary!=boundary ||
            !ReadingGrant(found->second,wb_.Authorization(),CurrentIso8601Utc()))
            return reject(ServiceErrorCode::WL_REVISION_CONFLICT,"任务来源或可见读数已变化，请在新修订重新申请");
        tick=ServiceTick();
        if (duration>(std::numeric_limits<std::uint64_t>::max)()-tick ||
            !wb_.Authorization().HasActiveGrant(principal,assign?"model_task:request":"model_task:claim",ctx.scope,CurrentIso8601Utc()))
            return reject(ServiceErrorCode::WL_AUTH_DENIED,"无法在当前授权范围续办此任务");
    }
    auto& task=found->second;
    if (owner ? task.requester!=principal : task.claimed_by!=principal)
        return reject(ServiceErrorCode::WL_AUTH_DENIED,"Task belongs to a different identity");
    if (assign && !wb_.Authorization().HasActiveGrant(principal,
        task.world_boundary.resource.kind=="world_draft"?"draft:read":"world:query",ctx.scope,now_timestamp))
        return reject(ServiceErrorCode::WL_AUTH_DENIED,"任务申请人已没有来源作品的读取权限");
    if (!owner && command=="renew" && (!ProviderCanClaim(task,principal) ||
        !wb_.Authorization().HasActiveGrant(principal,"model_task:submit",ctx.scope,now_timestamp)))
        return reject(ServiceErrorCode::WL_AUTH_DENIED,"当前提供者已不能提交此项计算");
    if (task.adopted || task.status=="cancelled" || task.status=="rejected" || (!owner && (task.status!="claimed" || Expired(task,tick) ||
        task.active_lease_token!=token))) return reject(ServiceErrorCode::WL_REVISION_CONFLICT,"Task or lease already closed");
    if (assign) {
        const auto revision=resource_revisions_.find(ref);
        if (task.execution!="leased" || task.candidate || (task.status!="open" && task.status!="claimed") ||
            revision==resource_revisions_.end() || expected!=revision->second || expected==(std::numeric_limits<u64>::max)())
            return reject(ServiceErrorCode::WL_REVISION_CONFLICT,"任务状态或修订已改变，待审核的结果须先处理");
        if (replacement) {
            auto next=task;
            next.provider=replacement;
            const auto& auth=wb_.Authorization();
            if (!ProviderCanClaim(next,*replacement) ||
                !auth.HasActiveGrant(*replacement,"model_task:claim",ctx.scope,now_timestamp) ||
                !auth.HasActiveGrant(*replacement,"model_task:submit",ctx.scope,now_timestamp))
                return reject(ServiceErrorCode::WL_AUTH_DENIED,"该提供者不能在当前范围领取并交付此版本的任务");
        }
        if (replacement==task.provider && (task.status=="open" || Expired(task,tick)))
            return reject(ServiceErrorCode::WL_REVISION_CONFLICT,"领取范围没有改变");
        task.provider=std::move(replacement);
    }
    if (command=="renew") {
        task.lease_expires_at_tick=tick+duration;
        task.active_lease_token=NewTaskLease();
    } else {
        if (cancel && !task.candidate_id.empty() && !adoption::Retire(wb_.Policies(),ctx.scope,"model_result",task.candidate_id))
            return reject(ServiceErrorCode::WL_REVISION_CONFLICT,"候选正在决定，暂时不能取消");
        task.status=cancel ? "cancelled" : "open";
        task.candidate.reset();
        task.candidate_id.clear();
        task.active_lease_token.clear();
        task.claimed_by.reset();
        task.lease_expires_at_tick=0;
    }
    const CommonTypedValue data{wb_.SchemaRefFor("TypedValue"),ModelReceipt(task,principal)};
    auto response=StoreResultLocked(op,task.task_ref,data);
    if (response.Succeeded() && cancel) QueueReadyProgramsLocked();
    return response;
}

core::CommonToolResult AgentExtensionWorkbench::HandleRequestModelTaskLocked(
        const core::CommonPrincipalRef& principal,
        const core::CommonRequestContext& ctx,
        const core::Value& input,
        std::string_view now_timestamp,std::unique_lock<std::mutex>& lock
    ) {
    std::string cap_id, task_cat = "evaluation", read_view = "model_read_scope";
    core::CommonVersionRef model_ref;
    core::CommonSnapshotRef world_snap;
    const core::Value* task_inp = core::Member(input, "input");
    if (!core::common_detail::ReadString(input, "capability_id", cap_id) ||
        !core::common_detail::ReadStruct(input, "model", model_ref) ||
        !core::common_detail::ReadStruct(input, "world", world_snap) ||
        !task_inp) {
        return MakePreAcceptanceError(
            core::ServiceErrorCode::WL_SCHEMA_INVALID, "accept", "Invalid request_model_task input", {});
    }
    std::optional<core::CommonPrincipalRef> provider;
    std::optional<core::CommonResourceRef> budget;
    bool reuse=false;
    std::string execution="leased";
    if (!core::common_detail::ReadOptStruct(input,"budget_ref",budget) ||
        (core::Member(input,"reuse") && !core::common_detail::ReadBool(input,"reuse",reuse)) ||
        (core::Member(input,"execution") && !core::common_detail::ReadString(input,"execution",execution)) ||
        (execution!="host" && execution!="leased") ||
        ((execution=="host" || reuse) && (core::Member(input,"provider") || model_ref.resource.kind=="provider_contract")))
        return MakePreAcceptanceError(core::ServiceErrorCode::WL_SCHEMA_INVALID,"accept",
            "宿主执行及计算复用只接受未指定提供者的登记制品",{world_snap.resource});
    if (!core::common_detail::ReadOptStruct(input,"provider",provider) ||
        (provider && (provider->authority!=wb_.Authority() || provider->subject.empty())) ||
        (core::Member(input,"task_category") && !core::common_detail::ReadString(input,"task_category",task_cat)) ||
        (core::Member(input,"read_view") && !core::common_detail::ReadString(input,"read_view",read_view)) ||
        task_cat.empty() || read_view!="model_read_scope")
        return MakePreAcceptanceError(core::ServiceErrorCode::WL_SCHEMA_INVALID,"accept",
            "Specify provider, task_category and model_read_scope",{world_snap.resource});

    auto accepted = wb_.Operations().SubmitOrReplayMutation(
        "worldloom_request_model_task", principal, ctx, input, wb_.Authorization(),
        "model_task:request", {world_snap.resource}, now_timestamp);
    if (!accepted.Succeeded() || !accepted.operation ||
        accepted.operation->status != core::OperationStatus::QUEUED) {
        return accepted;
    }
    const auto op_ref = accepted.operation->operation;
    (void)wb_.Operations().TransitionStatus(op_ref, core::OperationStatus::RUNNING);

    const auto reject=[&](core::ServiceErrorCode code,std::string message) {
        core::CommonToolResult rejected;
        (void)wb_.Operations().TransitionStatus(op_ref,core::OperationStatus::REJECTED,std::nullopt,
            core::CommonServiceError::Make(code,"decide",std::move(message),{world_snap.resource}),std::nullopt,{},&rejected);
        return rejected;
    };
    if (budget) {
        if (!wb_.Authorization().HasActiveGrant(principal,"budget:manage",ctx.scope,now_timestamp))
            return reject(core::ServiceErrorCode::WL_AUTH_DENIED,"当前身份不能支用此范围的计算预算");
        if (!BudgetAllows(wb_.Budgets(),*budget,ctx.scope)) return reject(core::ServiceErrorCode::WL_SCHEMA_INVALID,
            "请指定作用范围内的 model_evaluations 或 compute_units 预算");
    }
    const auto* readings=core::Member(input,"readings");
    core::Value bound;
    if (readings) {
        const auto resolve=external_bindings_.objective_snapshot;
        const auto opening=external_bindings_.model_opening;
        const auto view=TaskProgram::Text(*readings,"view");
        const bool author=view=="author";
        const bool draft=world_snap.resource.kind=="world_draft";
        const bool trial=world_snap.resource.kind=="world_definition";
        const bool instance=ctx.scope.instance && ctx.scope.branch && ctx.scope.world;
        const auto granted=[&](const char* key) {
            return wb_.Authorization().HasActiveGrant(principal,key,ctx.scope,now_timestamp);
        };
        if ((!author && view!="actor") || (author && !granted("draft:edit")) ||
            (draft && (ctx.scope.instance || ctx.scope.branch || ctx.scope.world || !granted("draft:read"))) ||
            (!draft && (!instance || !granted("world:query"))) ||
            ((draft || trial) && (!opening || !author || !granted("world:preview"))) ||
            (!draft && !trial && (!resolve || world_snap.resource.kind!="world" || *ctx.scope.world!=world_snap.resource)))
            return reject(core::ServiceErrorCode::WL_AUTH_DENIED,"请在获准实例或开局修订中指定可用的读数视角");
        std::optional<kernel::WorldSnapshot> snapshot;
        lock.unlock();
        try {
            snapshot=(draft || trial)?opening(world_snap,ctx.scope,principal):resolve(world_snap.resource,ctx.scope,principal,author);
        } catch (...) {lock.lock();return reject(core::ServiceErrorCode::WL_EXECUTION_FAILED,"无法取得世界读数");}
        lock.lock();
        if (!snapshot || (!draft && !trial && core::FormatRevisionU64(snapshot->revision)!=world_snap.revision))
            return reject(core::ServiceErrorCode::WL_REVISION_CONFLICT,"指定的来源修订或读取视角已改变");
        bound=*task_inp;
        std::string issue;
        if (!BindReadings(*readings,*snapshot,world_snap.revision,bound,issue))
            return reject(core::ServiceErrorCode::WL_SCHEMA_INVALID,issue);
        task_inp=&bound;
    }
    const bool contract=model_ref.resource.kind=="provider_contract";
    if (contract) {
        const auto found=provider_contracts_.find(model_ref);
        if (found==provider_contracts_.end() || !found->second.enabled || !found->second.Covers(ctx.scope) ||
            cap_id!=model_ref.resource.id || (provider && !found->second.Allows(*provider)))
            return reject(core::ServiceErrorCode::WL_CAPABILITY_MISSING,"所选契约或提供者在当前范围不可用");
        const auto& entry=found->second;
        if (!core::Member(input,"task_category")) task_cat=entry.category;
        std::string reason;
        if (task_cat!=entry.category || !entry.Input(*task_inp,reason)) return reject(
            core::ServiceErrorCode::WL_SCHEMA_INVALID,"任务类别或输入与契约不符 "+reason);
    } else {
        const auto version=model_versions_.find(model_ref);
        if (version==model_versions_.end() || !version->second.test_passed || version->second.capability_id!=cap_id)
            return reject(core::ServiceErrorCode::WL_CAPABILITY_MISSING,"This computation version is not registered");
        std::vector<std::int64_t> arguments;
        const auto source=extension_tasks_.find(version->second.source_task_ref);
        core::Value::Array values;
        if (source==extension_tasks_.end() || source->second.stage!="registered" ||
            source->second.tested_artifact_content_id!=version->second.artifact_content_id ||
            (source->second.toolchain=="worldloom_scalar" ? !ScalarPorts(source->second,*task_inp,values) :
                !NamedArguments(source->second,*task_inp,arguments)))
            return reject(core::ServiceErrorCode::WL_SCHEMA_INVALID,"请按所选版本的输入端口指定参数");
        if (reuse && source->second.toolchain!="worldloom_scalar" && source->second.toolchain!="wasm_c_subset")
            return reject(core::ServiceErrorCode::WL_SCHEMA_INVALID,"只允许复用确定性的可移植计算");
        if (task_cat!="evaluation") return reject(core::ServiceErrorCode::WL_SCHEMA_INVALID,"登记制品的任务类别为 evaluation");
    }
    if (!wb_.Authorization().HasActiveGrant(principal,world_snap.resource.kind=="world_draft" ?
        "draft:read" : "world:query",ctx.scope,now_timestamp))
        return reject(core::ServiceErrorCode::WL_AUTH_DENIED,"Task requires a readable source in scope");
    if (!TaskBoundaryCurrent(world_snap,ctx.scope,principal,lock))
        return reject(core::ServiceErrorCode::WL_REVISION_CONFLICT,"The requested source revision is unavailable");
    if (contract && (!provider_contracts_.contains(model_ref) || !provider_contracts_.at(model_ref).enabled))
        return reject(core::ServiceErrorCode::WL_REVISION_CONFLICT,"Provider contract is no longer active");
    ++next_mtask_seq_;
    ModelComputeTaskRecord mtask;
    mtask.task_ref = core::CommonResourceRef{wb_.Authority(), "model_task", "mtask-" + std::to_string(next_mtask_seq_)};
    mtask.requester=principal;
    if (ctx.parent_operation && ctx.business_key) {
        for (const auto& [key,job]:platform_tasks_) {
            if (job.run_parent!=ctx.parent_operation || job.run_key!=*ctx.business_key ||
                job.Executor()!=principal || job.scope!=ctx.scope || job.results.size()>=job.program.size() ||
                TaskProgram::Text(job.program[job.results.size()],"tool")!="worldloom_request_model_task") continue;
            if (job.state=="cancelling" || job.state=="cancelled")
                return reject(core::ServiceErrorCode::WL_RULE_REJECTED,"所属创作任务已取消");
            mtask.parent_task=key;
            break;
        }
    }
    mtask.scope=ctx.scope;
    mtask.provider=std::move(provider);
    mtask.capability_id = std::move(cap_id);
    mtask.model_ref = std::move(model_ref);
    mtask.task_category = std::move(task_cat);
    mtask.read_view = std::move(read_view);
    mtask.world_boundary = std::move(world_snap);
    mtask.input = *task_inp;
    if (readings) mtask.readings=*readings;
    mtask.budget=budget;
    mtask.execution=execution;
    const auto authorized=[&] {
        const auto now=core::CurrentIso8601Utc();
        const auto& access=wb_.Authorization();
        return ReadingGrant(mtask,access,now) && access.HasActiveGrant(principal,"model_task:request",ctx.scope,now) &&
            access.HasActiveGrant(principal,mtask.world_boundary.resource.kind=="world_draft" ?
                "draft:read":"world:query",ctx.scope,now) &&
            (!budget || access.HasActiveGrant(principal,"budget:manage",ctx.scope,now));
    };
    if (!authorized()) return reject(core::ServiceErrorCode::WL_AUTH_DENIED,"当前任务授权发生变化");
    if (reuse) {
        for (const auto& [key,previous]:model_tasks_) {
            if (!previous.adopted || previous.reused_from || previous.status!="completed" ||
                previous.requester!=mtask.requester || previous.scope!=mtask.scope || !previous.adopted_result ||
                previous.provider || previous.model_ref!=mtask.model_ref || previous.capability_id!=mtask.capability_id ||
                previous.world_boundary!=mtask.world_boundary || previous.task_category!=mtask.task_category ||
                previous.read_view!=mtask.read_view || previous.readings!=mtask.readings || previous.input!=mtask.input) continue;
            mtask.adopted_result=previous.adopted_result;
            mtask.reused_from=key;
            mtask.execution="reuse";
            mtask.adopted=true;
            mtask.status="completed";
            break;
        }
    }
    if (mtask.execution=="host") {
        core::Value result;
        core::ServiceErrorCode issue{};
        std::string message;
        if (!ComputeRegisteredLocked(mtask,op_ref,result,issue,message)) return reject(issue,std::move(message));
        if (!TaskInputsCurrent(mtask,lock))
            return reject(core::ServiceErrorCode::WL_REVISION_CONFLICT,"计算时输入边界已变化");
        if (!authorized()) return reject(core::ServiceErrorCode::WL_AUTH_DENIED,"计算时任务授权已改变");
        if (mtask.parent_task) {
            const auto active=platform_tasks_.find(*mtask.parent_task);
            if (active==platform_tasks_.end() || active->second.state=="cancelling" || active->second.state=="cancelled")
                return reject(core::ServiceErrorCode::WL_RULE_REJECTED,"所属任务已停止");
        }
        mtask.adopted_result=core::CommonTypedValue{wb_.SchemaRefFor("TypedValue"),std::move(result)};
        mtask.adopted=true;
        mtask.status="completed";
    }
    model_tasks_.insert_or_assign(mtask.task_ref, mtask);

    const core::CommonTypedValue data{wb_.SchemaRefFor("TypedValue"), mtask.ToValue()};
    if (mtask.adopted)
        return StoreResultLocked(op_ref,mtask.task_ref,data,{mtask.model_ref},{mtask.world_boundary},"model_result_receipt");
    return StoreResultLocked(op_ref,mtask.task_ref,data);
}

core::CommonToolResult AgentExtensionWorkbench::HandleClaimModelTaskLocked(
        const core::CommonPrincipalRef& principal,
        const core::CommonRequestContext& ctx,
        const core::Value& input,
        std::string_view now_timestamp,std::unique_lock<std::mutex>& lock
    ) {
    core::CommonResourceRef task_ref;
    std::string prov_cap;
    auto current_tick=ServiceTick();
    std::uint64_t lease_dur{};
    if (!core::common_detail::ReadStruct(input, "model_task", task_ref) ||
        !core::common_detail::ReadString(input, "provider_capability", prov_cap)) {
        return MakePreAcceptanceError(
            core::ServiceErrorCode::WL_SCHEMA_INVALID, "accept", "Invalid claim_model_task input", {});
    }
    if (!ReadIdentifier(input,"lease_seconds",lease_dur) || !lease_dur ||
        lease_dur>(std::numeric_limits<std::uint64_t>::max)()-current_tick)
        return MakePreAcceptanceError(core::ServiceErrorCode::WL_SCHEMA_INVALID,"accept","Specify positive lease_seconds",{task_ref});

    auto accepted = wb_.Operations().SubmitOrReplayMutation(
        "worldloom_claim_model_task", principal, ctx, input, wb_.Authorization(),
        "model_task:claim", {task_ref}, now_timestamp);
    if (!accepted.Succeeded() || !accepted.operation ||
        accepted.operation->status != core::OperationStatus::QUEUED) {
        return accepted;
    }
    const auto op_ref = accepted.operation->operation;
    (void)wb_.Operations().TransitionStatus(op_ref, core::OperationStatus::RUNNING);

    auto it = model_tasks_.find(task_ref);
    if (it == model_tasks_.end()) {
        core::CommonToolResult fail;
        (void)wb_.Operations().TransitionStatus(
            op_ref, core::OperationStatus::REJECTED, std::nullopt,
            core::CommonServiceError::Make(core::ServiceErrorCode::WL_SCHEMA_INVALID, "decide", "Model task not found", {task_ref}),
            std::nullopt, {}, &fail);
        return fail;
    }
    if (it->second.readings && it->second.scope==ctx.scope && it->second.requester && ProviderCanClaim(it->second,principal)) {
        const auto boundary=it->second.world_boundary;
        const auto owner=*it->second.requester;
        if (!TaskInputsCurrent(it->second,lock) ||
            (it=model_tasks_.find(task_ref))==model_tasks_.end() || it->second.world_boundary!=boundary ||
            it->second.requester!=owner) {
            core::CommonToolResult fail;
            (void)wb_.Operations().TransitionStatus(op_ref,core::OperationStatus::REJECTED,std::nullopt,
                core::CommonServiceError::Make(core::ServiceErrorCode::WL_REVISION_CONFLICT,"decide",
                    "任务对应的世界已经变化，请按当前修订重新取数",{task_ref}),std::nullopt,{},&fail);
            return fail;
        }
    }
    current_tick=ServiceTick();
    auto& mtask = it->second;
    const auto fresh=core::CurrentIso8601Utc();
    if (mtask.scope!=ctx.scope || !ProviderCanClaim(mtask,principal) || !ReadingGrant(mtask,wb_.Authorization(),fresh) ||
        !wb_.Authorization().HasActiveGrant(principal,"model_task:claim",ctx.scope,fresh) ||
        lease_dur>(std::numeric_limits<std::uint64_t>::max)()-current_tick ||
        (mtask.status!="open" && mtask.status!="claimed") ||
        !wb_.Authorization().HasActiveGrant(principal,"model_task:submit",ctx.scope,fresh)) {
        core::CommonToolResult denied;
        (void)wb_.Operations().TransitionStatus(op_ref,core::OperationStatus::REJECTED,std::nullopt,
            core::CommonServiceError::Make(core::ServiceErrorCode::WL_AUTH_DENIED,"decide",
                "Model task is not claimable in this scope",{task_ref}),std::nullopt,{},&denied);
        return denied;
    }
    if (prov_cap != mtask.capability_id) {
        core::CommonToolResult fail;
        (void)wb_.Operations().TransitionStatus(
            op_ref, core::OperationStatus::REJECTED, std::nullopt,
            core::CommonServiceError::Make(
                core::ServiceErrorCode::WL_CAPABILITY_MISSING, "decide",
                "Provider capability does not match requested task capability", {task_ref}),
            std::nullopt, {}, &fail);
        return fail;
    }
    if (mtask.adopted) {
        core::CommonToolResult fail;
        (void)wb_.Operations().TransitionStatus(
            op_ref, core::OperationStatus::REJECTED, std::nullopt,
            core::CommonServiceError::Make(
                core::ServiceErrorCode::WL_REVISION_CONFLICT, "decide", "Model task already adopted", {task_ref}),
            std::nullopt, {}, &fail);
        return fail;
    }
    if (mtask.status == "claimed" && current_tick < mtask.lease_expires_at_tick) {
        core::CommonToolResult fail;
        (void)wb_.Operations().TransitionStatus(
            op_ref, core::OperationStatus::REJECTED, std::nullopt,
            core::CommonServiceError::Make(
                core::ServiceErrorCode::WL_REVISION_CONFLICT, "decide",
                "Active model task lease has not expired yet", {task_ref}),
            std::nullopt, {}, &fail);
        return fail;
    }

    mtask.status = "claimed";
    mtask.claimed_by = principal;
    mtask.active_lease_token=NewTaskLease();
    mtask.lease_expires_at_tick = current_tick + lease_dur;

    const core::CommonTypedValue data{wb_.SchemaRefFor("TypedValue"),ModelReceipt(mtask,principal)};
    return StoreResultLocked(op_ref,mtask.task_ref,data);
}

core::CommonToolResult AgentExtensionWorkbench::HandleSubmitModelResultLocked(
        const core::CommonPrincipalRef& principal,
        const core::CommonRequestContext& ctx,
        const core::Value& input,
        std::string_view now_timestamp,std::unique_lock<std::mutex>& lock
    ) {
    core::CommonResourceRef task_ref;
    core::CommonVersionRef expected_model;
    std::string lease_token;
    core::CommonTypedValue result_tv;
    bool evaluate=false;
    if (!core::common_detail::ReadStruct(input,"model_task",task_ref) ||
        !core::common_detail::ReadStruct(input,"expected_model",expected_model) ||
        !core::common_detail::ReadString(input,"lease_token",lease_token) ||
        (core::Member(input,"evaluate") && !core::common_detail::ReadBool(input,"evaluate",evaluate)) ||
        (evaluate && (core::Member(input,"result") || expected_model.resource.kind=="provider_contract")) ||
        (!evaluate && !core::common_detail::ReadStruct(input,"result",result_tv))) {
        return MakePreAcceptanceError(core::ServiceErrorCode::WL_SCHEMA_INVALID,"accept",
            "请按任务版本提交结构化结果，或明确选择执行已登记制品",{});
    }
    if (evaluate) result_tv.schema=wb_.SchemaRefFor("TypedValue");
    auto accepted = wb_.Operations().SubmitOrReplayMutation(
        "worldloom_submit_model_result", principal, ctx, input, wb_.Authorization(),
        "model_task:submit", {task_ref}, now_timestamp);
    if (!accepted.Succeeded() || !accepted.operation ||
        accepted.operation->status != core::OperationStatus::QUEUED) {
        return accepted;
    }
    const auto op_ref = accepted.operation->operation;
    (void)wb_.Operations().TransitionStatus(op_ref, core::OperationStatus::RUNNING);

    const auto reject=[&](core::ServiceErrorCode code,std::string message) {
        core::CommonToolResult failed;
        (void)wb_.Operations().TransitionStatus(op_ref,core::OperationStatus::REJECTED,std::nullopt,
            core::CommonServiceError::Make(code,"decide",std::move(message),{task_ref}),std::nullopt,{},&failed);
        return failed;
    };
    const auto active=[&]()->ModelComputeTaskRecord* {
        auto it=model_tasks_.find(task_ref);
        if (it==model_tasks_.end() || it->second.scope!=ctx.scope || it->second.adopted ||
            it->second.status!="claimed" || it->second.claimed_by!=principal || Expired(it->second,ServiceTick()) ||
            lease_token.empty() || it->second.active_lease_token!=lease_token || it->second.model_ref!=expected_model)
            return nullptr;
        return &it->second;
    };
    auto* current=active();
    if (!current) return reject(core::ServiceErrorCode::WL_REVISION_CONFLICT,"Model version, task scope or lease changed");
    const auto permitted=[&](const ModelComputeTaskRecord& job) {
        const auto now=core::CurrentIso8601Utc();
        const auto& auth=wb_.Authorization();
        return job.requester && (!job.budget || auth.HasActiveGrant(*job.requester,"budget:manage",ctx.scope,now)) &&
            auth.HasActiveGrant(principal,"model_task:claim",ctx.scope,now) &&
            auth.HasActiveGrant(principal,"model_task:submit",ctx.scope,now) &&
            auth.HasActiveGrant(*job.requester,"model_task:request",ctx.scope,now) &&
            auth.HasActiveGrant(*job.requester,job.world_boundary.resource.kind=="world_draft" ?
                "draft:read":"world:query",ctx.scope,now);
    };
    if (!permitted(*current)) return reject(core::ServiceErrorCode::WL_AUTH_DENIED,"任务授权或读取范围已变化");
    const auto boundary=current->world_boundary;
    const bool offered=expected_model.resource.kind=="provider_contract";
    std::string candidate;
    if (result_tv.schema!=wb_.SchemaRefFor("TypedValue"))
        return reject(core::ServiceErrorCode::WL_SCHEMA_INVALID,"Expected a TypedValue");
    if (offered) {
        const auto contract=provider_contracts_.find(expected_model);
        if (contract==provider_contracts_.end() || !ProviderCanClaim(*current,principal))
            return reject(core::ServiceErrorCode::WL_AUTH_DENIED,"提供者不能提交这项任务");
        std::string issue;
        if (!contract->second.Output(result_tv.value,issue))
            return reject(core::ServiceErrorCode::WL_SCHEMA_INVALID,"结果与契约不符 "+issue);
        std::string message;
        if (core::SerializeCanonicalJson(core::Value(core::Value::Array{task_ref.ToValue(),boundary.ToValue(),
            expected_model.ToValue(),principal.ToValue(),op_ref.ToValue(),result_tv.ToValue()}),message)!=core::JsonError::NONE)
            return reject(core::ServiceErrorCode::WL_SCHEMA_INVALID,"候选结果超出可交付范围");
        candidate=core::Sha256::HashPrefixedHex(message);
    } else {
        const bool scalar=scalar_versions_.contains(expected_model);
        std::int64_t proposed{};
        if (!scalar && !evaluate && !QueryInteger(result_tv.value,proposed))
            return reject(core::ServiceErrorCode::WL_SCHEMA_INVALID,"计算结果需要整数");
        core::Value actual;
        core::ServiceErrorCode issue{};
        std::string reason;
        if (!ComputeRegisteredLocked(*current,op_ref,actual,issue,reason)) return reject(issue,std::move(reason));
        if (!evaluate && (scalar ? result_tv.value!=actual : core::Value(std::to_string(proposed))!=actual))
            return reject(core::ServiceErrorCode::WL_CONTENT_CONFLICT,"结果与登记的计算定义不符");
        result_tv.value=std::move(actual);
    }
    if (!TaskInputsCurrent(*current,lock))
        return reject(core::ServiceErrorCode::WL_REVISION_CONFLICT,"The input revision is no longer current");
    current=active();
    if (!current || current->world_boundary!=boundary || !ReadingGrant(*current,wb_.Authorization(),core::CurrentIso8601Utc()) || !ProviderCanClaim(*current,principal))
        return reject(core::ServiceErrorCode::WL_REVISION_CONFLICT,"Task, source or lease changed before adoption");
    if (!permitted(*current)) return reject(core::ServiceErrorCode::WL_AUTH_DENIED,"计算期间授权已变化");
    auto& mtask=*current;
    if (offered) {
        const auto source=core::Value(core::Value::Object{{"task",task_ref.ToValue()},{"boundary",boundary.ToValue()},
            {"model",expected_model.ToValue()},{"provider",principal.ToValue()}});
        std::string problem;
        EvaluationCharge meter(wb_.Budgets());
        if (!meter.Begin(mtask,op_ref,problem))
            return reject(core::ServiceErrorCode::WL_BUDGET_EXHAUSTED,problem);
        if (!meter.Close(mtask)) return reject(core::ServiceErrorCode::WL_EXECUTION_FAILED,"本次交付的计量状态待确定");
        if (!adoption::Track(wb_.Policies(),ctx.scope,"model_result",candidate,source,result_tv.ToValue(),1,problem))
            return reject(core::ServiceErrorCode::WL_RULE_REJECTED,problem);
    }
    mtask.active_lease_token.clear();
    mtask.lease_expires_at_tick=0;
    if (offered) {
        mtask.candidate_id=std::move(candidate);
        mtask.candidate=result_tv;
        mtask.status="submitted";
    } else {
        mtask.adopted=true;
        mtask.status="completed";
        mtask.adopted_result=result_tv;
    }

    const core::CommonTypedValue data{wb_.SchemaRefFor("TypedValue"),ModelReceipt(mtask,principal)};
    auto submitted=StoreResultLocked(op_ref,mtask.task_ref,data,{mtask.model_ref},{mtask.world_boundary},"model_result_receipt");
    if (submitted.Succeeded() && mtask.adopted) QueueReadyProgramsLocked();
    return submitted;
}

core::CommonToolResult AgentExtensionWorkbench::HandleSubmitActionLocked(
        const core::CommonPrincipalRef& principal,
        const core::CommonRequestContext& ctx,
        const core::Value& input,
        std::string_view now_timestamp, std::unique_lock<std::mutex>& lock,bool advance
    ) {
    core::CommonSnapshotRef world_snap;
    std::uint64_t rule_id_u64{},actor_pid_u64{},target_pid_u64{},req_id{},expected{};
    bool is_long_action{};
    if (!core::common_detail::ReadStruct(input,"world",world_snap) ||
        world_snap.resource.kind!="world" || world_snap.resource.authority!=wb_.Authority() ||
        (ctx.scope.world && *ctx.scope.world!=world_snap.resource) ||
        !core::ParseRevisionU64(world_snap.revision,expected) ||
        !ReadIdentifier(input,"rule_id",rule_id_u64) || !rule_id_u64 || !std::in_range<kernel::RuleId>(rule_id_u64) ||
        !ReadIdentifier(input,"actor_entity",actor_pid_u64) || !actor_pid_u64 ||
        (core::Member(input,"target_entity") && (!ReadIdentifier(input,"target_entity",target_pid_u64) || !target_pid_u64)) ||
        (core::Member(input,"request_id") && (!ReadIdentifier(input,"request_id",req_id) || !req_id)) ||
        (core::Member(input,"long_action") && !core::common_detail::ReadBool(input,"long_action",is_long_action)))
        return MakePreAcceptanceError(core::ServiceErrorCode::WL_SCHEMA_INVALID,"accept",
            "An action requires a world revision, rule_id and actor_entity in the selected scope",{});
    kernel::ActionId action_id{};
    kernel::ActionState requested=kernel::ActionState::PROPOSED;
    if (advance) {
        std::string command;
        if (!expected || !ReadIdentifier(input,"action_id",action_id) || !action_id ||
            !core::common_detail::ReadString(input,"command",command) ||
            core::Member(input,"parameters") || core::Member(input,"target_entity") || core::Member(input,"long_action"))
            return MakePreAcceptanceError(core::ServiceErrorCode::WL_SCHEMA_INVALID,"accept",
                "Select the current action, command and world revision",{world_snap.resource});
        if (command=="pause") requested=kernel::ActionState::WAITING;
        else if (command=="resume") requested=kernel::ActionState::RUNNING;
        else if (command=="cancel") requested=kernel::ActionState::CANCELLED;
        else if (command=="complete") requested=kernel::ActionState::COMPLETED;
        else return MakePreAcceptanceError(core::ServiceErrorCode::WL_SCHEMA_INVALID,"accept","Unknown action phase",{});
    } else {
        if (core::Member(input,"command") || core::Member(input,"action_id"))
            return MakePreAcceptanceError(core::ServiceErrorCode::WL_SCHEMA_INVALID,"accept","Use advance_action for a pending action",{});
        if (is_long_action) requested=kernel::ActionState::RUNNING;
    }
    const auto action=std::to_string(rule_id_u64);
    std::string params_str;
    if (const auto* value=core::Member(input,"parameters")) {
        if (!core::common_detail::ReadString(input,"parameters",params_str) &&
            core::SerializeCanonicalJson(*value,params_str)!=core::JsonError::NONE)
            return MakePreAcceptanceError(core::ServiceErrorCode::WL_SCHEMA_INVALID,"accept","Invalid parameters",{});
    }

    const auto* delivery=core::Member(input,"from_task");
    core::Value::Array evaluations;
    std::vector<core::CommonVersionRef> sources;
    if (delivery) {
        using core::Value;
        core::CommonResourceRef reference;
        core::u64 revision{};
        const auto* raw=core::Member(*delivery,"ports");
        const auto* fields=raw?std::get_if<Value::Object>(&raw->data):nullptr;
        const auto* constants=core::Member(input,"parameters");
        const auto* supplied=constants?std::get_if<Value::Object>(&constants->data):nullptr;
        if (advance || !expected || !fields || fields->empty() || fields->size()>64 || (constants && !supplied) ||
            !core::common_detail::ReadStruct(*delivery,"task",reference) ||
            !ReadIdentifier(*delivery,"expected_plan_revision",revision) || !revision ||
            TaskProgram::Text(*delivery,"completion_id").empty())
            return MakePreAcceptanceError(core::ServiceErrorCode::WL_SCHEMA_INVALID,"accept",
                "请指定求值任务、确切约定与修订、行动参数到交付物的映射和世界修订",{world_snap.resource});
        const auto it=platform_tasks_.find(reference);
        const auto grants=[&](const char* permission) {
            return wb_.Authorization().HasActiveGrant(principal,permission,ctx.scope,now_timestamp);
        };
        if (it==platform_tasks_.end() || it->second.scope!=ctx.scope ||
            (it->second.creator!=principal && it->second.Executor()!=principal) ||
            !grants("operation:read") || !grants("world:query") || !grants("model_task:request"))
            return MakePreAcceptanceError(core::ServiceErrorCode::WL_AUTH_DENIED,"accept",
                "当前身份不能在此范围使用该求值任务",{world_snap.resource});
        const auto& job=it->second;
        const auto* outputs=job.completion?core::Member(*job.completion,"outputs"):nullptr;
        if (!outputs || job.state!="completed" || job.plan_revision!=revision ||
            job.completion_id!=TaskProgram::Text(*delivery,"completion_id") || job.world_ref!=world_snap.resource)
            return MakePreAcceptanceError(core::ServiceErrorCode::WL_REVISION_CONFLICT,"accept",
                "所选交付物尚不可用或已更改",{reference});
        Value resolved(supplied?*supplied:Value::Object{});
        for (const auto& [port,output]:*fields) {
            const auto* name=std::get_if<std::string>(&output.data);
            const auto* spec=name?core::Member(*outputs,*name):nullptr;
            const Value* row=nullptr;
            const auto* value=spec?TaskProgram::Deliverable(*spec,job.results,row):nullptr;
            const auto* stored=row?core::Member(*row,"value"):nullptr;
            core::CommonResourceRef origin;
            if (port.empty() || core::Member(resolved,port) || !stored || !value ||
                !core::common_detail::ReadStruct(*stored,"source",origin) || !model_tasks_.contains(origin))
                return MakePreAcceptanceError(core::ServiceErrorCode::WL_SCHEMA_INVALID,"accept",
                    "请为参数 "+port+" 指定一项含来源的模型读数，且不要同时填写常量",{reference});
            const auto& model=model_tasks_.at(origin);
            const auto step=std::find_if(job.program.begin(),job.program.end(),[&](const auto& entry){
                return TaskProgram::Text(entry,"id")==TaskProgram::Text(*spec,"step");
            });
            std::string issue;
            const auto response=TaskView(model,true,ServiceTick());
            if (model.scope!=job.scope || model.world_boundary!=world_snap || model.parent_task!=job.task_ref ||
                !model.adopted || !model.adopted_result || step==job.program.end() ||
                TaskProgram::Text(*step,"tool")!="worldloom_get_model_task" ||
                !TaskProgram::Selectable(*step,response,issue) || TaskProgram::Result(*step,response)!=*stored)
                return MakePreAcceptanceError(core::ServiceErrorCode::WL_REVISION_CONFLICT,"accept",
                    "交付物不再对应同一任务和世界修订的已接收模型结果",{reference,origin});
            Value reading=*value;
            if (job.repeat && core::Member(*job.repeat,"convergence")) {
                if (const auto* number=std::get_if<std::string>(&value->data);
                    number && (core::ParseJson(*number,reading)!=core::JsonError::NONE ||
                        !std::holds_alternative<core::Decimal>(reading.data)))
                    return MakePreAcceptanceError(core::ServiceErrorCode::WL_SCHEMA_INVALID,"accept",
                        "收敛读数不能作为数值参数使用",{origin});
            }
            if (!ReadingGrant(model,wb_.Authorization(),now_timestamp))
                return MakePreAcceptanceError(core::ServiceErrorCode::WL_AUTH_DENIED,"accept","计算读数所属权限已变化",{reference});
            Value::Object trace{{"model",Value(model.capability_id)},{"version",Value(model.model_ref.version)},
                {"content_id",Value(model.model_ref.content_id)},{"model_task",origin.ToValue()},
                {"execution",Value(model.execution)},{"task",reference.ToValue()},{"output",Value(*name)},
                {"argument",Value(port)},{"boundary",model.world_boundary.ToValue()}};
            if (model.readings) trace.emplace_back("readings",*model.readings);
            if (model.reused_from) trace.emplace_back("reused_from",model.reused_from->ToValue());
            evaluations.emplace_back(std::move(trace));
            std::get<Value::Object>(resolved.data).emplace_back(port,std::move(reading));
            if (std::find(sources.begin(),sources.end(),model.model_ref)==sources.end()) sources.push_back(model.model_ref);
        }
        if (core::SerializeCanonicalJson(resolved,params_str)!=core::JsonError::NONE)
            return MakePreAcceptanceError(core::ServiceErrorCode::WL_SCHEMA_INVALID,"accept","行动输入过大",{reference});
    }

    auto accepted = wb_.Operations().SubmitOrReplayMutation(
        advance ? "worldloom_advance_action" : "worldloom_submit_action",principal,ctx,input, wb_.Authorization(),
        "world:action", {world_snap.resource}, now_timestamp);
    if (!accepted.Succeeded() || !accepted.operation ||
        accepted.operation->status != core::OperationStatus::QUEUED) {
        return accepted;
    }
    const auto op_ref = accepted.operation->operation;
    (void)wb_.Operations().TransitionStatus(op_ref, core::OperationStatus::RUNNING);

    const bool workbench_runtime = (!external_bindings_.hosted_action || (!ctx.scope.instance && !ctx.scope.branch)) &&
        wb_.GetWorldKernelSnapshot(world_snap.resource).has_value();
    if (workbench_runtime || external_bindings_.hosted_action) {
        kernel::ActionRequest kreq{};
        kernel::ActionReceipt receipt{};
        std::optional<kernel::ActionRecord> observed;
        bool coordinated_action = false;
        kernel::WorldTime after_time = 0;
        kernel::Revision after_rev = 0;
        kreq.action_id=action_id;
        kreq.requested_state=requested;
        kreq.actor = kernel::PersistentIdentity{actor_pid_u64};
        if (target_pid_u64 != 0) kreq.target = kernel::PersistentIdentity{target_pid_u64};
        kreq.rule_id = static_cast<kernel::RuleId>(rule_id_u64);
        kreq.request_id = req_id;
        kreq.expected_revision=expected;
        kreq.parameters = std::move(params_str);
        if (workbench_runtime) {
            wb_.WithWorldKernelRuntime(world_snap.resource, [&](kernel::WorldRuntime& live_rt) {
                kreq.address = live_rt.GetAddress();
                if (advance) {
                    const auto active=live_rt.GetActiveLongAction(action_id);
                    if (live_rt.GetRevision()!=expected) receipt.error_code=core::ErrorCode::ERR_WORLD_STALE_REVISION;
                    else if (!active || active->request.actor!=kreq.actor || active->request.rule_id!=kreq.rule_id)
                        receipt.error_code=core::ErrorCode::ERR_WORLD_ACTION_INVALID;
                    else receipt=live_rt.AdvanceLongAction(action_id,requested,std::nullopt,req_id);
                } else receipt = is_long_action ? live_rt.StartLongAction(kreq) : live_rt.SubmitAction(kreq);
                if (receipt.Succeeded() && (advance || ActionPending(ActionStage(receipt.state))))
                    observed=live_rt.GetAction(receipt.action_id);
                after_time = live_rt.GetWorldTime();
                after_rev = live_rt.GetRevision();
            });
        } else {
            const auto submit = external_bindings_.hosted_action;
            const auto read=external_bindings_.hosted_action_result;
            lock.unlock();
            try {
                receipt = submit(world_snap, ctx, principal, std::move(kreq), is_long_action,evaluations,coordinated_action);
            } catch (const std::exception& ex) {
                receipt.error_code = core::ErrorCode::ERR_WORLD_ACTION_INVALID;
                receipt.reason = ex.what();
            }
            if (read && receipt.Succeeded() && (advance || ActionPending(ActionStage(receipt.state)))) {
                try {observed=read(world_snap.resource,ctx.scope,principal,receipt.action_id);}
                catch (const std::exception&) {observed.reset();}
            }
            lock.lock();
            after_time = receipt.time;
            after_rev = receipt.revision;
        }
        // A coordinated operation can finish outside the local action ledger.
        const bool completed_externally = coordinated_action && receipt.error_code == core::ErrorCode::SUCCESS &&
            receipt.state == kernel::ActionState::COMPLETED;
        if ((!receipt.Succeeded() && !completed_externally) || receipt.state == kernel::ActionState::REJECTED || receipt.state == kernel::ActionState::FAILED) {
            core::CommonToolResult fail;
            (void)wb_.Operations().TransitionStatus(
                op_ref, core::OperationStatus::REJECTED, std::nullopt,
                core::CommonServiceError::Make(
                    receipt.error_code == core::ErrorCode::ERR_WORLD_STALE_REVISION
                        ? core::ServiceErrorCode::WL_REVISION_CONFLICT : core::ServiceErrorCode::WL_RULE_REJECTED, "decide",
                    receipt.reason.empty() ? "Authoritative WorldRuntime rejected action" : receipt.reason,
                    {world_snap.resource}),
                std::nullopt, {}, &fail);
            return fail;
        }
        ActionExecutionResult done_res;
        done_res.operation_ref = op_ref;
        done_res.model_artifacts=sources;
        if (delivery) done_res.from_task=*delivery;
        done_res.world_ref = world_snap.resource;
        done_res.action = action;
        done_res.scope=ctx.scope;
        done_res.stage=ActionStage(receipt.state);
        done_res.start_time=after_time;
        if (observed && !observed->phases.empty()) {
            done_res.first_revision=observed->phases.front().revision;
            done_res.start_time=observed->phases.front().time;
        } else if (!advance && !coordinated_action && ActionPending(done_res.stage)) done_res.first_revision=receipt.revision;
        if (!ActionPending(done_res.stage)) done_res.completion_time=after_time;
        done_res.reason = receipt.reason.empty()
            ? "Action adopted on authoritative WorldRuntime"
            : receipt.reason;
        done_res.action_id = receipt.action_id;
        done_res.revision = after_rev;
        if (!advance && !coordinated_action && ctx.parent_operation && ctx.business_key &&
            ActionPending(done_res.stage) && done_res.first_revision && receipt.action_id) {
            for (auto& [_,job]:platform_tasks_) {
                if (job.run_parent!=ctx.parent_operation || job.run_key!=*ctx.business_key ||
                    job.Executor()!=principal || job.scope!=ctx.scope || job.results.size()>=job.program.size() ||
                    TaskProgram::Text(job.program[job.results.size()],"tool")!="worldloom_submit_action") continue;
                auto& actions=job.action_requests;
                if (std::none_of(actions.begin(),actions.end(),[&](const auto& row) {
                    const auto* source=core::Member(row,"operation");
                    return source && *source==op_ref.ToValue();
                })) {
                    core::Value::Object entry{{"operation",op_ref.ToValue()},{"step",core::Value(job.active_step)},
                        {"round",core::Value(core::FormatRevisionU64(job.rounds.size()+1))},
                        {"executor",principal.ToValue()},{"stage",core::Value(done_res.stage)},
                        {"rule_id",core::Value(action)},{"action_id",core::Value(core::FormatRevisionU64(receipt.action_id))},
                        {"actor_entity",core::Value(core::FormatRevisionU64(actor_pid_u64))},
                        {"first_revision",core::Value(core::FormatRevisionU64(*done_res.first_revision))}};
                    if (observed && !observed->phases.empty())
                        entry.emplace_back("request_id",core::Value(core::FormatRevisionU64(observed->request.request_id)));
                    actions.emplace_back(std::move(entry));
                }
                break;
            }
        }
        action_results_[op_ref] = done_res.ToValue();
        core::Value::Object payload_obj;
        core::common_detail::PutField(payload_obj, "operation", op_ref.ToValue());
        if (delivery) {
            payload_obj.emplace_back("from_task",*delivery);
            payload_obj.emplace_back("model_artifacts",core::common_detail::ToValueArray(sources));
        }
        core::common_detail::PutField(payload_obj, "world", world_snap.resource.ToValue());
        core::common_detail::PutField(payload_obj, "action", core::Value{action});
        core::common_detail::PutField(payload_obj, "stage", core::Value{done_res.stage});
        core::common_detail::PutField(payload_obj, "action_id", core::Value{core::FormatRevisionU64(receipt.action_id)});
        core::common_detail::PutField(payload_obj, "revision", core::Value{core::FormatRevisionU64(after_rev)});
        core::common_detail::PutField(payload_obj, "world_time", core::Value{std::to_string(after_time)});
        core::common_detail::PutField(payload_obj, "reason", core::Value{done_res.reason});
        const core::CommonTypedValue data{
            wb_.SchemaRefFor("TypedValue"),
            core::common_detail::MakeObject(std::move(payload_obj))};
        return StoreResultLocked(op_ref,world_snap.resource,data,sources,
            {core::CommonSnapshotRef{world_snap.resource,core::FormatRevisionU64(after_rev)}},"action_receipt");
    }

    core::CommonToolResult fail;
    (void)wb_.Operations().TransitionStatus(
        op_ref, core::OperationStatus::REJECTED, std::nullopt,
        core::CommonServiceError::Make(
            core::ServiceErrorCode::WL_SCHEMA_INVALID, "decide", "World instance not found", {world_snap.resource}),
        std::nullopt, {}, &fail);
    return fail;
}

void AgentExtensionWorkbench::InterruptTaskActionsLocked(PlatformTaskRecord& task,
        const core::CommonPrincipalRef& principal,std::unique_lock<std::mutex>& lock) {
    using namespace core;
    if (!task.interruption) return;
    const auto original=*task.interruption;
    const auto scope=original.scope;
    const auto can_interrupt=[&] {
        const auto now=CurrentIso8601Utc();
        return scope.world && task.scope==scope && task.Executor()==principal &&
            !wb_.Authorization().ProposalsOnly(principal) &&
            wb_.Authorization().HasActiveGrant(principal,"world:query",scope,now) &&
            wb_.Authorization().HasActiveGrant(principal,"world:action",scope,now);
    };
    std::size_t pending{};
    for (auto& request:task.action_requests) {
        if (!ActionPending(TaskProgram::Text(request,"stage"))) continue;
        auto& row=std::get<Value::Object>(request.data);
        const auto set=[&](const char* field,Value value) {
            const auto it=std::find_if(row.begin(),row.end(),[&](const auto& item){return item.first==field;});
            if (it==row.end()) row.emplace_back(field,std::move(value));else it->second=std::move(value);
        };
        const auto defer=[&](std::string message) {
            set("interruption",Value("unresolved"));
            set("reason",Value(std::move(message)));
            ++pending;
        };
        CommonResourceRef source;
        ActionExecutionResult saved;
        if (!can_interrupt() || !common_detail::ReadStruct(request,"operation",source) ||
            !action_results_.contains(source) || !ActionExecutionResult::FromValue(action_results_.at(source),saved) ||
            saved.world_ref!=*scope.world || saved.scope!=scope || !saved.first_revision || !saved.action_id ||
            saved.operation_ref!=source || saved.action!=TaskProgram::Text(request,"rule_id") ||
            FormatRevisionU64(*saved.action_id)!=TaskProgram::Text(request,"action_id") ||
            FormatRevisionU64(*saved.first_revision)!=TaskProgram::Text(request,"first_revision")) {
            defer("需要当前执行授权和原行动的完整提交记录");
            continue;
        }
        const auto world=saved.world_ref;
        const auto id=*saved.action_id;
        const auto inspect=external_bindings_.hosted_action_result;
        const auto head=external_bindings_.hosted_action_head;
        std::optional<kernel::ActionRecord> current;
        u64 revision{};
        if (scope.instance || scope.branch) {
            if (head && inspect) {
                lock.unlock();
                try {
                    revision=head(world,scope,principal);
                    current=inspect(world,scope,principal,id);
                } catch (...) {current.reset();}
                lock.lock();
            }
        } else if (wb_.GetWorldKernelSnapshot(world)) {
            current=wb_.WithWorldKernelRuntime(world,[&](kernel::WorldRuntime& instance) {
                revision=instance.GetRevision();
                return instance.GetAction(id);
            });
        }
        if (!can_interrupt() || !current || current->phases.empty() || !revision ||
            current->phases.front().revision!=*saved.first_revision || current->phases.front().time!=saved.start_time ||
            saved.action!=std::to_string(current->request.rule_id) ||
            FormatRevisionU64(current->request.actor.value)!=TaskProgram::Text(request,"actor_entity") ||
            (Member(request,"request_id") && FormatRevisionU64(current->request.request_id)!=TaskProgram::Text(request,"request_id"))) {
            defer("原行动、控制权限或实例边界已改变");
            continue;
        }
        const auto phase=ActionStage(current->state);
        set("stage",Value(phase));
        if (!ActionPending(phase)) {
            set("interruption",Value("already_settled"));
            set("reason",Value("已在请求中止前结算"));
            set("revision",Value(FormatRevisionU64(current->revision)));
            continue;
        }
        auto context=original;
        std::string key;
        if (!ComputeValueContentId(Value(Value::Array{task.task_ref.ToValue(),source.ToValue(),
            original.parent_operation?original.parent_operation->ToValue():Value{},Value(FormatRevisionU64(revision))}),key)) {
            defer("无法固定本次中止操作");
            continue;
        }
        context.business_key="stop-"+key.substr(7);
        const CommonSnapshotRef boundary{world,FormatRevisionU64(revision)};
        Value input(Value::Object{{"command",Value("cancel")},{"world",boundary.ToValue()},
            {"action_id",Value(FormatRevisionU64(id))},{"rule_id",Value(saved.action)},
            {"actor_entity",Value(FormatRevisionU64(current->request.actor.value))}});
        auto response=HandleSubmitActionLocked(principal,context,input,CurrentIso8601Utc(),lock,true);
        if (response.operation) set("interrupt_operation",response.operation->operation.ToValue());
        if (!response.Succeeded() || !response.data || TaskProgram::Text(response.data->value,"stage")!="cancelled") {
            defer(response.error?response.error->reason:"中止尚未取得生效结果");
            continue;
        }
        set("revision",Value(TaskProgram::Text(response.data->value,"revision")));
        set("stage",Value("cancelled"));
        set("interruption",Value("cancelled"));
        set("reason",Value("已按行动开始时的条款取消"));
    }
    task.interruption.reset();
    task.interrupt_pending=pending>0;
    if (pending) task.problem="任务已停止，仍有 "+std::to_string(pending)+" 项行动未确认中止或结算";
    else if (task.problem.starts_with("任务已停止，仍有")) task.problem.clear();
}

core::CommonToolResult AgentExtensionWorkbench::HandleGetActionResultLocked(
        const core::CommonPrincipalRef& principal,
        const core::CommonRequestContext& ctx,
        const core::Value& input,
        std::string_view now_timestamp,std::unique_lock<std::mutex>& lock
    ) {
    core::CommonOperationLookup lookup;
    if (!core::common_detail::ReadStruct(input, "lookup", lookup)) {
        return MakePreAcceptanceError(
            core::ServiceErrorCode::WL_SCHEMA_INVALID, "accept", "Invalid get_action_result lookup", {});
    }
    auto op_res = wb_.Operations().GetOperation(lookup, principal, wb_.Authorization(), now_timestamp,&ctx.scope);
    if (!op_res.operation) {
        return op_res;
    }
    const auto ait = action_results_.find(op_res.operation->operation);
    if (ait != action_results_.end()) {
        std::string view = "player";
        (void)core::common_detail::ReadString(input, "view", view);
        ActionExecutionResult copy;
        if (!ActionExecutionResult::FromValue(ait->second, copy))
            return MakePreAcceptanceError(core::ServiceErrorCode::WL_EXECUTION_FAILED, "deliver",
                                          "Cannot read the stored action receipt", {ait->first});
        if (copy.scope && *copy.scope!=ctx.scope)
            return MakePreAcceptanceError(core::ServiceErrorCode::WL_AUTH_DENIED,"deliver","Select the submission scope",{copy.world_ref});
        const auto can_read=[&] {
            return wb_.Authorization().HasActiveGrant(principal,"world:query",ctx.scope,now_timestamp) &&
                (view=="player" || (view=="author" &&
                    wb_.Authorization().HasActiveGrant(principal,"draft:edit",ctx.scope,now_timestamp)));
        };
        if (!can_read()) return MakePreAcceptanceError(core::ServiceErrorCode::WL_AUTH_DENIED,"deliver",
            "Action view not granted",{copy.world_ref});
        if (ActionPending(copy.stage) && copy.action_id) {
            std::optional<kernel::ActionRecord> live;
            if (const auto read=external_bindings_.hosted_action_result;read && (ctx.scope.instance || ctx.scope.branch)) {
                lock.unlock();
                try { live=read(copy.world_ref,ctx.scope,principal,*copy.action_id); }
                catch (...) {lock.lock();throw;}
                lock.lock();
            } else if (wb_.GetWorldKernelSnapshot(copy.world_ref)) {
                live=wb_.WithWorldKernelRuntime(copy.world_ref,[&](kernel::WorldRuntime& world) {
                    return world.GetAction(*copy.action_id);
                });
            }
            if (!can_read()) return MakePreAcceptanceError(core::ServiceErrorCode::WL_AUTH_DENIED,"deliver",
                "Action permission has changed",{copy.world_ref});
            if (!live || live->phases.empty() || copy.action!=std::to_string(live->request.rule_id) ||
                (copy.first_revision && live->phases.front().revision!=*copy.first_revision))
                return MakePreAcceptanceError(core::ServiceErrorCode::WL_REVISION_CONFLICT,"deliver",
                    "Action history unavailable at this boundary",{copy.world_ref});
            copy.stage=ActionStage(live->state);
            copy.start_time=live->phases.front().time;
            copy.first_revision=live->phases.front().revision;
            copy.revision=live->revision;
            copy.reason=live->reason;
            if (ActionPending(copy.stage)) copy.completion_time.reset();
            else copy.completion_time=live->time;
        }
        if (view!="author") {
            copy.reason=copy.stage;
            copy.model_artifacts.clear();
            copy.from_task.reset();
        }
        if (op_res.Succeeded()) {
            op_res.data = core::CommonTypedValue{wb_.SchemaRefFor("TypedValue"), copy.ToValue()};
        }
    }
    return op_res;
}

core::CommonToolResult AgentExtensionWorkbench::HandleCheckCompatibilityLocked(
        const core::CommonPrincipalRef& principal,
        const core::CommonRequestContext& ctx,
        const core::Value& input,
        std::string_view now_timestamp
    ) {
    const auto auth_dec = wb_.Authorization().EvaluateAuthorization(
        core::CommonAuthorizationRequest{
            wb_.CatalogResource(), principal, "capability:list", {wb_.CatalogResource()},
            ctx.scope, ctx.purpose, "check_compatibility", core::AuthorizationPhase::DELIVER},
        now_timestamp);
    if (auth_dec.outcome != core::AuthorizationOutcome::ALLOWED) {
        core::CommonToolResult denied;
        denied.error = auth_dec.error;
        return denied;
    }
    std::string cap_id;
    (void)core::common_detail::ReadString(input, "capability_id", cap_id);
    auto current=models_by_capability_.find(cap_id);
    core::CommonVersionRef target;
    if (core::Member(input,"model")) {
        if (!core::common_detail::ReadStruct(input,"model",target))
            return MakePreAcceptanceError(core::ServiceErrorCode::WL_SCHEMA_INVALID,"accept","Invalid model version",{});
    } else if (current!=models_by_capability_.end()) target=current->second;
    auto found=model_versions_.find(target);
    const bool registered=found!=model_versions_.end() && found->second.capability_id==cap_id;
    core::Value::Array missing,dependencies;
    ExecutionIsolationRequirements reqs;
    if (cap_id.empty() || (core::Member(input,"require_process_fault_isolation") &&
        !core::common_detail::ReadBool(input,"require_process_fault_isolation",reqs.require_process_fault_isolation)) ||
        (core::Member(input,"require_controlled_memory") &&
        !core::common_detail::ReadBool(input,"require_controlled_memory",reqs.require_controlled_memory)))
        return MakePreAcceptanceError(core::ServiceErrorCode::WL_SCHEMA_INVALID,"accept","Invalid compatibility request",{});
    ExtensionFlow flow;
    std::string reason;
    if (!registered) missing.emplace_back("registered_model");
    else if (!BindFlowLocked(extension_tasks_.at(found->second.source_task_ref),flow,reason)) missing.emplace_back(reason);
    else for (const auto& node:flow.nodes) {
        const auto& ref=*node.task->built_artifact_ref;
        const auto binding=exec_.GetModelExecutionBinding(ref);
        if (!binding || binding->artifact_content_id!=ref.content_id ||
            (binding->lifecycle_stage!=CatalogModelLifecycleStage::REGISTERED &&
             binding->lifecycle_stage!=CatalogModelLifecycleStage::ADOPTED)) {
            missing.emplace_back(node.task->capability_id+"/execution_binding");
            continue;
        }
        const auto report=exec_.CheckExecutionIsolation(reqs,*binding);
        for (const auto& key:report.missing_guarantees) missing.emplace_back(node.task->capability_id+"/"+key);
        if (ref!=target) dependencies.push_back(ref.ToValue());
    }
    core::CommonToolResult res;
    res.data = core::CommonTypedValue{
        wb_.SchemaRefFor("TypedValue"),
        core::common_detail::MakeObject(core::Value::Object{
            {"capability_id", core::Value{cap_id}},
            {"compatible",core::Value{missing.empty()}},
            {"dependencies",core::Value(std::move(dependencies))},
            {"inputs",core::op_detail::ToStringArray(flow.ports)},
            {"model",registered ? target.ToValue() : core::Value{}},
            {"missing_guarantees",core::Value(std::move(missing))},
        })};
    return res;
}

core::CommonToolResult AgentExtensionWorkbench::StoreResultLocked(
        const core::CommonResourceRef& operation,const core::CommonResourceRef& target,
        const core::CommonTypedValue& data,std::vector<core::CommonVersionRef> artifacts,
        std::vector<core::CommonSnapshotRef> boundaries,std::string receipt_kind) {
    using namespace core;
    if (boundaries.empty() || boundaries.back().resource!=target) {
        auto& current=resource_revisions_[target];
        if (current==(std::numeric_limits<u64>::max)()) {
            CommonToolResult failed;
            (void)wb_.Operations().TransitionStatus(operation,OperationStatus::FAILED,std::nullopt,
                CommonServiceError::Make(ServiceErrorCode::WL_EXECUTION_FAILED,"persist","Resource revision exhausted",{target}),
                std::nullopt,{},&failed);
            return failed;
        }
        boundaries.push_back({target,FormatRevisionU64(++current)});
    }
    const auto record=boundaries.back();
    const auto directory=wb_.PersistenceDirectory();
    const auto saved=directory.empty() || (SaveExtensionStateLocked(directory) && wb_.SaveToDirectory(directory));
    return wb_.Operations().RecordAdoptionApplied(operation,{wb_.Authority(),"adoption_decision","dec-"+operation.id},
        std::move(boundaries),{{wb_.Authority(),std::move(receipt_kind),"receipt-"+operation.id}},std::move(artifacts),
        data,{CommonPersistenceReceipt{record,wb_.DefaultStorageProfileRef(),
            directory.empty() ? PersistenceLevel::MEMORY : PersistenceLevel::DURABLE,
            saved ? PersistenceStatus::CONFIRMED : PersistenceStatus::FAILED,
            CommonResourceRef{wb_.Authority(),"persistence_receipt","prec-"+operation.id}}});
}

bool AgentExtensionWorkbench::SaveExtensionStateLocked(const std::string& dir) const {
    if (!core::IsValidPathString(dir)) return false;
    core::Value::Array tasks_arr;
    for (const auto& [k, rec] : extension_tasks_) { (void)k; tasks_arr.push_back(rec.ToValue()); }
    core::Value::Array models_arr;
    // The last item per capability is the version selected for unpinned requests.
    for (const auto& [ref,model]:model_versions_)
        if (models_by_capability_.at(model.capability_id)!=ref) models_arr.push_back(model.ToValue());
    for (const auto& [_,ref]:models_by_capability_) models_arr.push_back(model_versions_.at(ref).ToValue());
    auto model_links = [](const auto& links, const char* key) {
        core::Value::Array rows;
        for (const auto& [ref, models] : links)
            rows.emplace_back(core::Value::Object{{key, ref.ToValue()}, {"models", core::common_detail::ToValueArray(models)}});
        return core::Value(std::move(rows));
    };
    core::Value::Array providers;
    for (const auto& [_,contract]:provider_contracts_) providers.push_back(contract.ToValue());
    core::Value::Array compute_tasks,actions;
    for (const auto& [_, task] : model_tasks_) compute_tasks.push_back(task.ToValue());
    for (const auto& [_, action] : action_results_) actions.push_back(action);
    core::Value::Array revisions;
    for (const auto& [target,version]:resource_revisions_)
        revisions.push_back(core::CommonSnapshotRef{target,core::FormatRevisionU64(version)}.ToValue());
    core::Value::Array objectives;
    for (const auto& [_,entry]:objectives_) objectives.push_back(entry.ToValue());
    core::Value::Array plans;
    for (const auto& [_,task]:platform_tasks_) plans.push_back(task.ToValue());
    const auto records=[](const auto& entries) {
        core::Value::Object result;
        for (const auto& [id,item]:entries) result.emplace_back(id,item);
        return core::Value(std::move(result));
    };
    core::Value::Object fields{
        {"next_ext_seq", core::Value{core::FormatRevisionU64(next_ext_seq_)}},
        {"next_mtask_seq", core::Value{core::FormatRevisionU64(next_mtask_seq_)}},
        {"tasks", core::Value{std::move(tasks_arr)}},
        {"models", core::Value{std::move(models_arr)}},
        {"worlds", core::Value{stored_world_payloads_}},
        {"release_to_models", model_links(release_to_models_, "release")},
        {"model_tasks", core::Value(std::move(compute_tasks))},
        {"provider_contracts",core::Value(std::move(providers))},
        {"next_platform_seq",core::Value(core::FormatRevisionU64(next_platform_seq_))},
        {"objectives",core::Value(std::move(objectives))},
        {"platform_tasks",core::Value(std::move(plans))},
        {"resource_revisions",core::Value(std::move(revisions))},
        {"classes",class_versions_.Save()},
        {"history_changes",records(history_change_records_)},
        {"retention",records(retention_records_)},
        {"action_results", core::Value(std::move(actions))},
        {"execution", exec_.ToValue()},
    };
    if (stored_world_sequence_)
        fields.emplace_back("next_ext_world_seq", core::Value{core::FormatRevisionU64(*stored_world_sequence_)});
    const auto doc = core::common_detail::MakeObject(std::move(fields));
    return core::op_detail::WriteJsonFileAtomically(
        (::worldloom::core::PlatformPath(dir) / "extensions.json").string(), doc);
}

bool AgentExtensionWorkbench::LoadExtensionStateFromValueLocked(const core::Value& doc) {
    const core::Value* t_val = core::Member(doc, "tasks");
    const core::Value* m_val = core::Member(doc, "models");
    const core::Value* w_val = core::Member(doc, "worlds");
    const core::Value* e_val = core::Member(doc, "execution");
    const auto* t_arr = t_val ? std::get_if<core::Value::Array>(&t_val->data) : nullptr;
    const auto* m_arr = m_val ? std::get_if<core::Value::Array>(&m_val->data) : nullptr;
    const auto* w_arr = w_val ? std::get_if<core::Value::Array>(&w_val->data) : nullptr;
    if (!t_arr || !m_arr || !w_arr || !e_val) return false;
    if (!core::op_detail::ReadU64String(doc, "next_ext_seq", next_ext_seq_) ||
        !core::op_detail::ReadU64String(doc, "next_mtask_seq", next_mtask_seq_)) {
        return false;
    }
    if (core::Member(doc, "next_ext_world_seq") && !core::op_detail::ReadU64String(doc, "next_ext_world_seq", stored_world_sequence_.emplace()))
        return false;
    if (!exec_.LoadFromValue(*e_val)) return false;
    if (const auto* types=core::Member(doc,"classes");types && !class_versions_.Load(wb_.Authority(),*types)) return false;

    auto read_rows = [&doc](const char* name, auto read) {
        const auto* value = core::Member(doc, name);
        if (!value) return true;
        const auto* rows = std::get_if<core::Value::Array>(&value->data);
        return rows && std::all_of(rows->begin(), rows->end(), read);
    };
    if (core::Member(doc,"next_platform_seq") &&
        !core::op_detail::ReadU64String(doc,"next_platform_seq",next_platform_seq_)) return false;
    if (!read_rows("resource_revisions",[&](const core::Value& row) {
        core::CommonSnapshotRef reference;
        core::u64 revision{};
        return core::CommonSnapshotRef::FromValue(row,reference) && reference.resource.authority==wb_.Authority() &&
            core::ParseRevisionU64(reference.revision,revision) && revision && resource_revisions_.emplace(reference.resource,revision).second;
    })) return false;
    if (!read_rows("objectives",[&](const core::Value& row) {
        WorldObjective record;
        if (!record.Restore(row) || record.reference.resource.authority!=wb_.Authority()) return false;
        const auto ref=record.reference;
        return objectives_.emplace(ref,std::move(record)).second;
    })) return false;
    if (!read_rows("platform_tasks",[&](const core::Value& row) {
        PlatformTaskRecord task;
        if (!PlatformTaskRecord::FromValue(row,task) || task.task_ref.kind!="task" || task.task_ref.authority!=wb_.Authority() ||
            !task.plan_revision || (task.state!="planned" && task.state!="running" && task.state!="paused" &&
            task.state!="cancelled" && task.state!="completed" && task.state!="pausing" &&
            task.state!="cancelling" && task.state!="waiting" && task.state!="unmet" && task.state!="review" && task.state!="blocked")) return false;
        if (!task.program.empty() && (task.state=="running" || task.state=="pausing" || task.state=="cancelling")) {
            task.state=task.state=="cancelling" ? "cancelled" : "paused";
            task.problem=task.active_step.empty() ? "宿主重新载入，任务停在已保存步骤之后" :
                "步骤 "+task.active_step+" 被中断，继续时将沿用原业务标识";
        }
        const auto id=task.task_ref;
        return platform_tasks_.emplace(id,std::move(task)).second;
    })) return false;
    auto read_records=[&](const char* name,auto& container) {
        const auto* data=core::Member(doc,name);
        if (!data) return true;
        const auto* items=std::get_if<core::Value::Object>(&data->data);
        if (!items) return false;
        for (const auto& [key,value]:*items)
            if (key.empty() || !std::holds_alternative<core::Value::Object>(value.data) ||
                !container.emplace(key,value).second) return false;
        return true;
    };
    if (!read_records("history_changes",history_change_records_) || !read_records("retention",retention_records_))
        return false;
    auto read_links = [&](const char* name, const char* key, auto& links) {
        return read_rows(name, [&](const core::Value& row) {
            typename std::decay_t<decltype(links)>::key_type ref;
            std::vector<core::CommonVersionRef> models;
            return core::common_detail::ReadStruct(row, key, ref) && core::common_detail::ReadArray(row, "models", models) &&
                links.emplace(std::move(ref), std::move(models)).second;
        });
    };
    if (!read_links("release_to_models","release",release_to_models_)) return false;
    if (!read_rows("provider_contracts",[&](const core::Value& row) {
        ProviderContract contract;
        if (!contract.Load(wb_.Authority(),row)) return false;
        const auto ref=contract.reference;
        return provider_contracts_.emplace(ref,std::move(contract)).second;
    })) return false;
    if (!read_rows("model_tasks", [&](const core::Value& row) {
            ModelComputeTaskRecord task;
            if (!ModelComputeTaskRecord::FromValue(row, task)) return false;
            const auto ref = task.task_ref;
            return model_tasks_.emplace(ref, std::move(task)).second;
        })) return false;
    if (!read_rows("action_results", [&](const core::Value& row) {
            ActionExecutionResult action;
            if (!ActionExecutionResult::FromValue(row, action)) return false;
            const auto ref = action.operation_ref;
            return action_results_.emplace(ref, row).second;
        })) return false;

    extension_tasks_.clear();
    for (const auto& item : *t_arr) {
        ExtensionTaskRecord rec;
        if (!ExtensionTaskRecord::FromValue(item, rec)) return false;
        extension_tasks_.insert_or_assign(rec.task_ref, std::move(rec));
    }
    models_by_capability_.clear();
    model_versions_.clear();
    wasm_modules_by_content_.clear();
    native_libs_by_content_.clear();
    integer_models_.clear();
    for (const auto& item : *m_arr) {
        RegisteredModelArtifact mod;
        if (!RegisteredModelArtifact::FromValue(item, mod)) return false;
        if (!InstallExecutableArtifactLocked(mod)) return false;
        const auto ref=mod.model_ref;
        models_by_capability_.insert_or_assign(mod.capability_id,ref);
        if (!model_versions_.emplace(ref,std::move(mod)).second) return false;
    }
    stored_world_payloads_ = *w_arr;
    return true;
}

std::string AgentExtensionWorkbench::ArtifactOutputDirLocked() {
    if (!custom_artifact_dir_.empty()) return custom_artifact_dir_;
    if (auto_artifact_dir_.empty()) {
        auto_artifact_dir_ = (std::filesystem::temp_directory_path() /
            ("wl_ext_art_" + std::to_string(reinterpret_cast<std::uintptr_t>(this)))).string();
    }
    return auto_artifact_dir_;
}

bool AgentExtensionWorkbench::ExecuteArtifactQueryLocked(
        std::string_view format,
        const WasmBytecodeModule* wasm_mod,
        const DynamicLibraryHandle* native_lib,
        ProcessWorkerSandboxHost* worker_host,
        const std::string& entry,std::span<const std::int64_t> arguments,
        std::int64_t& out_val,
        std::string* out_diag) {
    if (format == "native_shared") {
        if (native_lib == nullptr || !native_lib->IsLoaded()) {
            if (out_diag) *out_diag = "Native shared library not loaded";
            return false;
        }
        if (entry=="worldloom_ext_query_i64" && arguments.size()==2) {
            if (auto fn=native_lib->GetSymbol<ExtQueryI64Fn>(entry.c_str())) {
                out_val=fn(arguments[0],arguments[1]);
                return true;
            }
        }
        if (out_diag) *out_diag="Native artifact requires a matching two-integer entry";
        return false;
    }
    if (format == "worker_exe") {
        if (worker_host == nullptr || !worker_host->IsRunning()) {
            if (out_diag) *out_diag = "Worker process not running";
            return false;
        }
        core::Value::Array args;
        for (auto n:arguments) args.emplace_back(std::to_string(n));
        const core::Value req(core::Value::Object{{"op",core::Value(entry)},{"args",core::Value(std::move(args))}});
        core::Value resp;
        if (!worker_host->SendRequestWithTimeout(req, resp, 5000ULL, out_diag)) return false;
        const auto* status = core::Member(resp, "ok");
        if (status && *status != core::Value(true)) return false;
        if (const auto* rm = core::Member(resp, "result")) {
            if (const auto* d = std::get_if<core::Decimal>(&rm->data)) {
                return core::ParseJsonInteger(d->text, out_val);
            }
            if (const auto* s = std::get_if<std::string>(&rm->data)) {
                return AuthoringWorkbenchService::ParseSignedI64(*s, out_val);
            }
        }
        return false;
    }
    // Default: Wasm bytecode VM execution
    if (wasm_mod == nullptr) {
        if (out_diag) *out_diag = "Wasm module not decoded";
        return false;
    }
    WasmSandboxInstance sb(1u, 0u, 1u, 100'000ULL);
    WasmSandboxHost vm;
    if (!wasm_mod->Imports().empty() || wasm_mod->StartFunc()) {
        if (out_diag) *out_diag="Pure model bindings cannot depend on ambient imports or start functions";
        return false;
    }
    if (vm.Instantiate(*wasm_mod, sb, kMaxWasmPagesAllowed, out_diag) != core::ErrorCode::SUCCESS) {
        return false;
    }
    const auto exp_idx = wasm_mod->FindExportedFunc(entry);
    if (!exp_idx.has_value()) {
        if (out_diag) *out_diag = "Wasm module exports no callable function";
        return false;
    }
    const auto& ftype = wasm_mod->GetFuncTypeByIndex(*exp_idx);
    std::vector<WasmValue> args;
    if (ftype.params.size()!=arguments.size()) {
        if (out_diag) *out_diag="Declared input count does not match the export";
        return false;
    }
    args.reserve(ftype.params.size());
    for (std::size_t i=0;i<arguments.size();++i) {
        const auto val=arguments[i];
        if (ftype.params[i] == WasmValType::I64) {
            args.push_back(WasmValue::MakeI64(val));
        } else if (ftype.params[i]==WasmValType::I32 && std::in_range<std::int32_t>(val)) {
            args.push_back(WasmValue::MakeI32(static_cast<std::int32_t>(val)));
        } else {
            if (out_diag) *out_diag="Input cannot be represented by this integer export";
            return false;
        }
    }
    std::vector<WasmValue> results;
    if (vm.CallExport(entry, args, results, out_diag) != core::ErrorCode::SUCCESS) {
        return false;
    }
    if (results.size() != 1 || (results[0].type != WasmValType::I32 && results[0].type != WasmValType::I64)) {
        if (out_diag) *out_diag = "Wasm model query did not return an integer";
        return false;
    }
    if (results[0].type == WasmValType::I64) {
        out_val = results[0].AsI64();
    } else {
        out_val = static_cast<std::int64_t>(results[0].AsI32());
    }
    return true;
}

void AgentExtensionWorkbench::PublishArtifactCapability(const RegisteredModelArtifact& mod) {
    CommonCapabilityDescriptor desc;
    desc.reference = core::CommonVersionRef{
        core::CommonResourceRef{wb_.Authority(), "capability", mod.capability_id},
        mod.model_ref.version, mod.model_ref.content_id};
    desc.input_schema = wb_.SchemaRefFor("TypedValue");
    desc.output_schema = wb_.SchemaRefFor("TypedValue");
    desc.error_schema = wb_.SchemaRefFor("ServiceError");
    desc.dependencies = mod.dependencies;
    desc.execution = core::CommonTypedValue{wb_.SchemaRefFor("Identifier"), core::Value{"model"}};
    desc.combination = core::CommonTypedValue{wb_.SchemaRefFor("Identifier"), core::Value{"exact"}};
    desc.retention = core::CommonTypedValue{wb_.SchemaRefFor("Identifier"), core::Value{"retained"}};
    desc.validation = core::CommonTypedValue{wb_.SchemaRefFor("Identifier"), core::Value{"verified"}};
    desc.availability = "registered";
    desc.compatible_profiles = {wb_.ScalarProfileRef(), wb_.RelationsProfileRef()};
    wb_.RegisterCapability(std::move(desc));
}

bool AgentExtensionWorkbench::InstallExecutableArtifactLocked(const RegisteredModelArtifact& mod,
        const ExecutionBindingDeclaration* pending) {
    const auto task = extension_tasks_.find(mod.source_task_ref);
    if (task == extension_tasks_.end() || task->second.capability_id != mod.capability_id ||
        task->second.tested_artifact_content_id != mod.artifact_content_id ||
        mod.model_ref.content_id != mod.artifact_content_id) return false;
    std::string binary_id, actual;
    std::vector<core::u8> wasm;
    CompiledScalar scalar;
    if (mod.artifact_format=="worldloom_scalar") {
        std::string reason;
        if (task->second.toolchain!="worldloom_scalar" || !HasPassingCases(task->second) ||
            !BuildScalarLocked(task->second,scalar,reason,true)) return false;
        binary_id=scalar.content_id;
    } else if (mod.artifact_format == "wasm") {
        if (!ext_detail::DecodeHexBytes(mod.compiled_wasm_hex, wasm) || wasm.empty()) return false;
        binary_id = core::Sha256::HashPrefixedHex(wasm);
    } else if (mod.artifact_format == "native_shared" || mod.artifact_format == "worker_exe") {
        std::ifstream input(core::PlatformPath(mod.compiled_binary_path), std::ios::binary);
        if (!input) return false;
        const std::string bytes{std::istreambuf_iterator<char>(input), {}};
        if (bytes.empty() || input.bad()) return false;
        binary_id = core::Sha256::HashPrefixedHex(bytes);
    } else return false;
    if (!ExtensionArtifactId(task->second, binary_id, actual) || actual != mod.artifact_content_id) return false;
    if (mod.artifact_format=="worldloom_scalar") {
        scalar_versions_.insert_or_assign(mod.model_ref,std::move(scalar));
    } else if (mod.artifact_format=="native_shared" || mod.artifact_format=="worker_exe") {
        const auto saved=exec_.GetModelExecutionBinding(mod.model_ref);
        const auto* contract=pending?pending:saved?&*saved:nullptr;
        if (!contract || !mod.test_passed || !HasPassingCases(task->second)) return false;
        std::shared_ptr<DynamicLibraryHandle> library;
        if (mod.artifact_format=="native_shared") {
            library=std::make_shared<DynamicLibraryHandle>();
            if (!library->Open(mod.compiled_binary_path)) return false;
        }
        std::string issue;
        auto model=InstalledCalculation::Registered(mod.artifact_content_id,mod.compiled_binary_path,mod.artifact_format,
            binary_id,task->second.entry,task->second.inputs,*contract,library,issue);
        if (!model) return false;
        if (library) native_libs_by_content_.insert_or_assign(mod.artifact_content_id,std::move(library));
        integer_models_.insert_or_assign(mod.artifact_content_id,std::move(model));
    } else if (mod.artifact_format == "wasm") {
        auto module = std::make_shared<WasmBytecodeModule>();
        if (!WasmBytecodeModule::Decode(wasm, *module)) return false;
        wasm_modules_by_content_[mod.artifact_content_id] = std::move(module);
    }
    return true;
}

bool AgentExtensionWorkbench::EvaluateModelI64Locked(
        const core::CommonVersionRef& model,std::span<const std::int64_t> arguments,std::int64_t& out_val) const {
    const auto version=model_versions_.find(model);
    if (version==model_versions_.end()) return false;
    const auto source=extension_tasks_.find(version->second.source_task_ref);
    if (source==extension_tasks_.end()) return false;
    const auto& task=source->second;
    if (task.dependencies.empty()) return InvokeModelLocked(model,arguments,out_val);
    ExtensionFlow graph;
    std::string reason;
    std::vector<std::int64_t> resolved;
    return BindFlowLocked(task,graph,reason) && graph.ports==task.ports &&
        PrepareInvocationLocked(graph,arguments,resolved,reason) && InvokeModelLocked(model,resolved,out_val);
}

bool AgentExtensionWorkbench::InvokeModelLocked(
        const core::CommonVersionRef& model,
        std::span<const std::int64_t> arguments,
        std::int64_t& out_val
    ) const {
    const auto mit=model_versions_.find(model);
    if (mit==model_versions_.end()) return false;
    const auto binding=exec_.GetModelExecutionBinding(model);
    if (!binding || binding->artifact_content_id!=model.content_id ||
        (binding->lifecycle_stage!=CatalogModelLifecycleStage::REGISTERED &&
         binding->lifecycle_stage!=CatalogModelLifecycleStage::ADOPTED)) return false;
    const auto& mod=mit->second;
    const auto contract=extension_tasks_.find(mod.source_task_ref);
    if (contract==extension_tasks_.end() || contract->second.inputs.size()!=arguments.size() ||
        contract->second.entry.empty()) return false;
    const auto& entry=contract->second.entry;
    if (mod.artifact_format=="native_shared" || mod.artifact_format=="worker_exe") {
        const auto found=integer_models_.find(mod.artifact_content_id);
        std::string diagnostic;
        return found!=integer_models_.end() && found->second->Run(arguments,out_val,diagnostic);
    }
    const auto wit = wasm_modules_by_content_.find(mod.artifact_content_id);
    const WasmBytecodeModule* wp = wit != wasm_modules_by_content_.end() ? wit->second.get() : nullptr;
    return ExecuteArtifactQueryLocked("wasm", wp, nullptr, nullptr, entry,arguments,out_val);
}

core::Value AgentExtensionWorkbench::InspectExtensionState() const {
    std::lock_guard<std::mutex> lock(mutex_);
    core::Value::Object out;

    core::Value::Array ext_arr;
    ext_arr.reserve(extension_tasks_.size());
    for (const auto& [_, rec] : extension_tasks_) {
        ext_arr.push_back(rec.ToValue());
    }
    core::common_detail::PutField(out, "extension_tasks", core::Value{std::move(ext_arr)});

    core::Value::Array mod_arr;
    mod_arr.reserve(model_versions_.size());
    for (const auto& [_,mod]:model_versions_) {
        mod_arr.push_back(mod.ToValue());
    }
    core::common_detail::PutField(out, "registered_models", core::Value{std::move(mod_arr)});

    core::Value::Array task_arr;
    task_arr.reserve(model_tasks_.size());
    for (const auto& [_, task] : model_tasks_) {
        task_arr.push_back(TaskView(task,false,ServiceTick()));
    }
    core::common_detail::PutField(out, "model_tasks", core::Value{std::move(task_arr)});

    core::Value::Array act_arr;
    act_arr.reserve(action_results_.size());
    for (const auto& [_, act] : action_results_) {
        ActionExecutionResult current;
        if (ActionExecutionResult::FromValue(act, current)) act_arr.push_back(current.ToValue());
    }
    core::common_detail::PutField(out, "action_results", core::Value{std::move(act_arr)});

    return core::common_detail::MakeObject(std::move(out));
}

} // namespace worldloom::package
