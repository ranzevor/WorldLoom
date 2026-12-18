#include "mcp_resource_views.hpp"
#include <worldloom/core/operation_progress.hpp>
#include <set>
#include <worldloom/external/world_http_ws_server.hpp>
#include <worldloom/external/mcp_bridge_service.hpp>
#include <chrono>
#include <charconv>
#include <ctime>
#include <iomanip>
#include <future>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#ifdef _MSC_VER
#pragma comment(lib, "ws2_32.lib")
#endif
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

namespace worldloom::external {

McpBridgeService::McpBridgeService() = default;

void McpBridgeService::BindKernelEventSource(const kernel::WorldRuntime* runtime) {
    std::lock_guard<std::mutex> lock(mutex_);
    kernel_event_source_ = runtime;
    last_kernel_event_rev_ = 0;
}

void McpBridgeService::RegisterKernelEventSource(std::string world_key, const kernel::WorldRuntime* runtime) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (runtime == nullptr) {
        kernel_event_sources_.erase(world_key);
        return;
    }
    auto& entry = kernel_event_sources_[std::move(world_key)];
    if (entry.runtime != runtime) {
        entry.runtime = runtime;
        entry.last_rev = runtime->GetRevision();
    }
}

void McpBridgeService::UnregisterKernelEventSource(std::string_view world_key) {
    std::lock_guard<std::mutex> lock(mutex_);
    kernel_event_sources_.erase(std::string(world_key));
}

std::string McpBridgeService::CurrentUtcIso8601() {
    return core::CurrentIso8601Utc();
}

void McpBridgeService::SetClockOverride(std::optional<std::string> fixed_iso8601) {
    std::lock_guard<std::mutex> lock(mutex_);
    clock_override_ = std::move(fixed_iso8601);
}

std::string McpBridgeService::ResolveTimestamp(std::string_view explicit_ts) const {
    if (!explicit_ts.empty()) return std::string(explicit_ts);
    std::lock_guard<std::mutex> lock(mutex_);
    if (clock_override_.has_value() && !clock_override_->empty()) return *clock_override_;
    return CurrentUtcIso8601();
}

bool McpBridgeService::IsVersionSupported(std::string_view ver) const {
    return ver==kMcpBaselineProtocolVersion;
}

std::vector<McpNotificationRecord> McpBridgeService::DrainNotificationsSince(std::uint64_t after_cursor) const {
    std::lock_guard<std::mutex> lock(mutex_);
    std::vector<McpNotificationRecord> out;
    for (const auto& n : notifications_) {
        if (n.cursor > after_cursor) out.push_back(n);
    }
    return out;
}

core::Value McpBridgeService::ProcessJsonRpcValue(
        const core::Value& req,
        std::optional<std::string_view> auth_token,
        std::string_view transport_protocol_version,
        std::string_view now_timestamp,
        std::vector<McpNotificationRecord>* emitted_notifications) {
    std::function<McpRequestTools()> factory;
    {
        std::lock_guard guard(mutex_);
        factory=tools_factory_;
    }
    return Dispatch(req,auth_token,transport_protocol_version,ResolveTimestamp(now_timestamp),emitted_notifications,
                    factory ? factory() : McpRequestTools{});
}

namespace {
core::JsonLimits RequestLimits() {
    core::JsonLimits limits;
    limits.max_bytes=8u*1024u*1024u;
    limits.max_nodes=262144u;
    limits.max_string_bytes=4u*1024u*1024u;
    return limits;
}

std::string EncodeResponse(const core::Value& response) {
    if (std::holds_alternative<std::monostate>(response.data)) return {};
    std::string line;
    core::JsonDiagnostic diagnostic;
    const auto kind=core::SerializeCanonicalJson(response,line,&diagnostic,mcp_detail::ResultLimits());
    if (kind==core::JsonError::NONE) return line;
    const auto* id=core::Member(response,"id");
    if (kind!=core::JsonError::MAX_DEPTH && kind!=core::JsonError::MAX_NODES &&
        kind!=core::JsonError::MAX_STRING_BYTES && kind!=core::JsonError::MAX_BYTES &&
        kind!=core::JsonError::MAX_CONTAINER_ITEMS) {
        const auto error=mcp_detail::MakeJsonRpcError(id?*id:core::Value{},-32603,
            kind==core::JsonError::DUPLICATE_KEY?"Duplicate property in result":"Cannot serialize MCP result",
            core::Value(core::Value::Object{{"code",core::Value("WL_RESPONSE_ENCODING")},
                {"path",core::Value(diagnostic.pointer.substr(0,512))}}));
        return mcp_detail::SerializeLineJson(error);
    }
    auto failure=mcp_detail::MakeJsonRpcError(id ? *id : core::Value{},-32603,
        "Result cannot fit a single frame. Use a smaller observation window or read the operation by its business key.",
        core::Value(core::Value::Object{{"code",core::Value("WL_RESPONSE_LIMIT")},
            {"maxBytes",mcp_detail::MakeIntDecimalValue(static_cast<std::int64_t>(mcp_detail::ResultLimits().max_bytes))}}));
    return mcp_detail::SerializeLineJson(failure);
}

std::string ControlledMethod(std::string_view name,const core::Value& arguments) {
    std::string operation;
    if (name=="worldloom_authoring_delivery" && core::Member(arguments,"op") &&
        *core::Member(arguments,"op")==core::Value("open")) return "export";
    if (name=="worldloom_request_world_advancement") return "step";
    if (name=="worldloom_evaluate_objective") return "evaluate_objective";
    if (name=="worldloom_preview_world") return "preview";
    if (name=="worldloom_query_world") return "query";
    if (name=="worldloom_control_task") {
        if (const auto* input=core::Member(arguments,"input")) (void)core::common_detail::ReadString(*input,"command",operation);
    } else (void)core::common_detail::ReadString(arguments,"op",operation);
    return operation;
}

bool ControlledOperation(const std::string& operation) {
    return operation=="publish" || operation=="create" || operation=="route" || operation=="export" || operation=="query" || operation=="synthesize" || operation=="start" || operation=="plan" || operation=="act" || operation=="offer" || operation=="stage" ||
        operation=="preview" || operation=="preview_offer" || operation=="stage_offer" || operation=="commission" || operation=="resume" || operation=="rehearse" || operation=="sample" || operation=="evaluate_objective" || operation=="observe" ||
        operation=="step" || operation=="edit" || operation=="save";
}

std::string Recipient(const McpRequestTools::Caller& actor) {
    return actor ? mcp_detail::SerializeLineJson(actor->ToValue()) : std::string{};
}

std::string RpcKey(const core::Value& id) {
    return mcp_detail::SerializeLineJson(id);
}

bool RequestId(const core::Value& id) {
    if (const auto* number=std::get_if<core::Decimal>(&id.data)) {
        core::i64 n{};
        return core::ParseJsonInteger(number->text,n);
    }
    return std::holds_alternative<std::string>(id.data);
}
} // namespace

core::Value McpBridgeService::Dispatch(
        const core::Value& req, std::optional<std::string_view> auth_token,
        std::string_view transport_protocol_version, std::string_view now_timestamp,
        std::vector<McpNotificationRecord>* emitted_notifications, const McpRequestTools& service) {
    const core::Value id = core::Member(req, "id") ? *core::Member(req, "id") : core::Value{};
    std::string jsonrpc_ver;
    std::string method;
    if (!core::common_detail::ReadString(req, "jsonrpc", jsonrpc_ver) || jsonrpc_ver != "2.0" ||
        !core::common_detail::ReadString(req, "method", method)) {
        return mcp_detail::MakeJsonRpcError(id, -32600, "Invalid JSON-RPC 2.0 request");
    }

    const core::Value params = core::Member(req, "params")
        ? *core::Member(req, "params")
        : core::Value{core::Value::Object{}};
    const auto meta_ver=ExtractMetaProtocolVersion(params);
    auto effective_ver=meta_ver.value_or(std::string(transport_protocol_version));
    if (const auto* meta=core::Member(params,"_meta")) {
        const auto* caps=core::Member(*meta,"io.modelcontextprotocol/clientCapabilities");
        if (!std::holds_alternative<core::Value::Object>(meta->data) ||
            (core::Member(*meta,"io.modelcontextprotocol/protocolVersion") && !meta_ver) ||
            (caps && !std::holds_alternative<core::Value::Object>(caps->data)))
            return mcp_detail::MakeJsonRpcError(id,-32602,"Invalid protocol metadata");
    }
    if (method=="initialize" && core::Member(params,"protocolVersion")) {
        std::string requested;
        if (!core::common_detail::ReadString(params,"protocolVersion",requested) || (meta_ver && requested!=*meta_ver))
            return mcp_detail::MakeJsonRpcError(id,-32602,"Protocol versions do not agree");
        effective_ver=std::move(requested);
    }
    const bool notification=!core::Member(req,"id");
    if (!notification && !RequestId(id)) return mcp_detail::MakeJsonRpcError(id,-32600,"Invalid request id");
    if (!std::holds_alternative<core::Value::Object>(params.data))
        return mcp_detail::MakeJsonRpcError(id,-32602,"Named parameters required");

    if (!IsVersionSupported(effective_ver)) {
        core::Value::Array sup_arr{core::Value(std::string(kMcpBaselineProtocolVersion))};
        core::Value err_data(core::Value::Object{
            {"code", core::Value{"WL_PROTOCOL_UNSUPPORTED"}},
            {"supportedVersions", core::Value{std::move(sup_arr)}}});
        return mcp_detail::MakeJsonRpcError(
            id, -32602, "Unsupported MCP protocol version: " + effective_ver, std::move(err_data));
    }

    McpRequestTools::Caller principal;
    McpRequestTools session;
    bool restricted=false;
    if (service.channel) {
        std::string supplied;
        if (!auth_token || auth_token->empty()) {
            if (const auto* meta=core::Member(params,"_meta"))
                (void)core::common_detail::ReadString(*meta,"authorizationToken",supplied);
        }
        const auto credential=auth_token && !auth_token->empty()?*auth_token:std::string_view(supplied);
        restricted=service.channel(credential,principal,session);
        if (restricted) {
            if (!principal || !session.call) {
                if (notification) return {};
                return mcp_detail::MakeJsonRpcError(id,-32001,"Session unavailable or expired");
            }
            session.started=service.started;
            session.notify=service.notify;
            session.stream_progress=service.stream_progress;
        }
    }
    if (!restricted) principal=ResolveCaller(params,auth_token);
    if (service.admission) {
        const auto reason=service.admission(principal);
        if (!reason.empty()) {
            if (notification) return {};
            return mcp_detail::MakeJsonRpcError(id,-32001,reason);
        }
    }
    const auto& tools=restricted?session:service;
    if (notification) {
        if (method=="notifications/cancelled" && principal) {
            const auto* cancel_id=core::Member(params,"requestId");
            if (!cancel_id || !RequestId(*cancel_id)) return {};
            std::lock_guard guard(mutex_);
            const auto entry=active_calls_.find({Recipient(principal),RpcKey(*cancel_id)});
            if (entry!=active_calls_.end()) entry->second->store(true);
        }
        return {};
    }
    if (method == "server/discover" || method == "initialize" || method == "tools/list") {
        auto result = method == "tools/list" ? DescribeTools(effective_ver)
                                              : DescribeServer(effective_ver, bool(tools.resources && tools.read));
        if (principal && tools.tool_revision)
            TrackCatalog(Recipient(principal),"tools",tools.tool_revision(principal));
        if (tools.discover) tools.discover(principal, result, now_timestamp);
        if (method=="tools/list") {
            const auto tools_it=std::find_if(result.begin(),result.end(),[](const auto& pair){return pair.first=="tools";});
            if (tools_it!=result.end()) {
                auto& entries=std::get<core::Value::Array>(tools_it->second.data);
                std::uint64_t requested=128,offset{};
                if (const auto* field=core::Member(params,"limit")) {
                    const auto* limit=std::get_if<core::Decimal>(&field->data);
                    if (!limit || !core::ParseJsonInteger(limit->text,requested) || !requested || requested>256)
                        return mcp_detail::MakeJsonRpcError(id,-32602,"limit must be between 1 and 256");
                }
                if (entries.size()>requested || core::Member(params,"cursor")) {
                    core::Value::Array index;
                    for (const auto& entry:entries) if (const auto* name=core::Member(entry,"name")) index.push_back(*name);
                    const auto key=core::Sha256::HashPrefixedHex(mcp_detail::SerializeLineJson(core::Value(core::Value::Array{
                        core::Value(effective_ver),core::Value(Recipient(principal)),core::Value(std::move(index))})))+"/";
                    if (core::Member(params,"cursor")) {
                        std::string page;
                        if (!core::common_detail::ReadString(params,"cursor",page) || !page.starts_with(key) ||
                            !core::ParseRevisionU64(std::string_view(page).substr(key.size()),offset) ||
                            !offset || offset>=entries.size()) return mcp_detail::MakeJsonRpcError(id,-32602,"Tool catalog or identity changed");
                    }
                    const auto end=(std::min)(entries.size(),static_cast<std::size_t>(offset+requested));
                    const bool next=end<entries.size();
                    entries.resize(end);
                    entries.erase(entries.begin(),entries.begin()+static_cast<std::ptrdiff_t>(offset));
                    if (next) result.emplace_back("nextCursor",core::Value(key+std::to_string(end)));
                }
            }
        }
        return mcp_detail::MakeJsonRpcResult(id, core::common_detail::MakeObject(std::move(result)));
    }
    if (method == "tools/call") {
        return HandleToolsCall(id, params, principal, effective_ver, now_timestamp,
                               emitted_notifications, tools);
    }
    if (method == "ping") return mcp_detail::MakeJsonRpcResult(id, core::Value{core::Value::Object{}});
    if ((method.starts_with("resources/") || method=="prompts/list" || method=="prompts/get" ||
         method=="completion/complete") && tools.resources && tools.read)
        return HandleResources(id,method,params,principal,tools);
    if (method=="subscriptions/close") {
        std::string sub;
        if (!principal || !core::common_detail::ReadString(params,"subscriptionId",sub) || sub.empty())
            return mcp_detail::MakeJsonRpcError(id,-32602,"Authenticated subscriptionId required");
        std::lock_guard guard(mutex_);
        const auto recipient=Recipient(principal);
        subscriptions_.erase({recipient,sub});
        auto watch=watched_resources_.lower_bound({recipient,sub,{}});
        while (watch!=watched_resources_.end() && watch->first.principal==recipient && watch->first.channel==sub)
            watch=watched_resources_.erase(watch);
        return mcp_detail::MakeJsonRpcResult(id,core::Value(core::Value::Object{}));
    }
    if (method == "subscriptions/listen") {
        return HandleSubscriptionsListen(id, params, principal, effective_ver, tools);
    }
    return mcp_detail::MakeJsonRpcError(id, -32601, "Method not found: " + method);
}

std::string McpBridgeService::ProcessJsonRpcText(
        std::string_view request_json,
        std::optional<std::string_view> auth_token,
        std::string_view transport_protocol_version,
        std::string_view now_timestamp,
        std::ostream* diagnostic_err,
        std::vector<McpNotificationRecord>* emitted_notifications) {
    core::Value parsed;
    core::JsonDiagnostic jdiag;
    const auto lim=RequestLimits();
    if (core::ParseJson(request_json, parsed, &jdiag, lim) != core::JsonError::NONE) {
        if (diagnostic_err) *diagnostic_err << "[mcp-bridge] parse error: " << jdiag.message << '\n';
        return mcp_detail::SerializeLineJson(
            mcp_detail::MakeJsonRpcError(core::Value{}, -32700, "JSON parse error: " + jdiag.message));
    }
    if (diagnostic_err) {
        std::string m;
        if (core::common_detail::ReadString(parsed, "method", m)) {
            *diagnostic_err << "[mcp-bridge] dispatch method=" << m << '\n';
        }
    }
    const core::Value resp = ProcessJsonRpcValue(
        parsed, auth_token, transport_protocol_version, now_timestamp, emitted_notifications);
    return EncodeResponse(resp);
}

std::optional<std::string> McpBridgeService::ExtractMetaProtocolVersion(const core::Value& params) {
    if (const core::Value* meta = core::Member(params, "_meta")) {
        std::string v;
        if (core::common_detail::ReadString(*meta, "io.modelcontextprotocol/protocolVersion", v)) return v;
    }
    return std::nullopt;
}

core::Value::Object McpBridgeService::DescribeServer(
        std::string_view effective_ver,
        bool resources
    ) const {
    core::Value::Array vers;
    ProfilesProvider profiles;
    std::string server_name;
    {
        std::lock_guard guard(mutex_);
        vers.emplace_back(std::string(kMcpBaselineProtocolVersion));
        profiles=profiles_fn_;
        server_name=name_;
    }
    core::Value::Array prof_arr;
    if (profiles) prof_arr=profiles();
    core::Value::Object caps{
        {"tools", core::Value{core::Value::Object{{"listChanged", core::Value{true}}}}},
        {"subscriptions", core::Value{core::Value::Object{{"listen", core::Value{true}},{"filters",core::Value{true}},{"startAtCurrent",core::Value{true}},{"resourceChannels",core::Value{true}}}}},
    };
    if (resources) {
        caps.emplace_back("prompts",core::Value(core::Value::Object{{"listChanged",core::Value(true)}}));
        caps.emplace_back("completions",core::Value(core::Value::Object{}));
    }
    if (resources) caps.emplace_back("resources",core::Value(core::Value::Object{
        {"subscribe",core::Value(true)},{"listChanged",core::Value(true)}}));
    core::Value::Object res{
        {"protocolVersion", core::Value{std::string(effective_ver)}},
        {"serverInfo", core::Value{core::Value::Object{{"name", core::Value{server_name}}, {"version", core::Value{"1"}}}}},
        {"supportedVersions", core::Value{std::move(vers)}},
        {"capabilities", core::common_detail::MakeObject(std::move(caps))},
        {"serviceProfiles", core::Value{std::move(prof_arr)}},
    };
    return res;
}

core::Value::Object McpBridgeService::DescribeTools(std::string_view effective_ver) const {
    ToolsProvider provider;
    {
        std::lock_guard guard(mutex_);
        provider=tools_fn_;
    }
    core::Value::Array t_arr;
    if (provider) t_arr=provider();
    core::Value::Object res{
        {"protocolVersion", core::Value{std::string(effective_ver)}},
        {"tools", core::Value{std::move(t_arr)}},
    };
    return res;
}

McpRequestTools::Caller McpBridgeService::ResolveCaller(
        const core::Value& params, std::optional<std::string_view> auth_token) const {
    std::string supplied;
    if (!auth_token || auth_token->empty()) {
        const auto* meta = core::Member(params, "_meta");
        if (!meta || !core::common_detail::ReadString(*meta, "authorizationToken", supplied) || supplied.empty())
            return std::nullopt;
        auth_token = supplied;
    }
    ResolvePrincipalFn resolve;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        resolve = resolve_principal_fn_;
    }
    core::CommonPrincipalRef principal;
    if (!resolve || !resolve(*auth_token,principal)) return std::nullopt;
    return principal;
}

void McpBridgeService::NotifyStudio(core::Value notice) {
    std::lock_guard guard(mutex_);
    notifications_.push_back({++notification_seq_,"notifications/worldloom/studio",std::move(notice),{}});
    TrimNotificationsLocked();
}

void McpBridgeService::TrackCatalog(const std::string& principal,std::string_view kind,std::string revision) {
    if (principal.empty() || revision.empty()) return;
    std::lock_guard guard(mutex_);
    auto& previous=catalog_revisions_[{principal,std::string(kind)}];
    if (!previous.empty() && previous!=revision) {
        const auto event="notifications/"+std::string(kind)+"/list_changed";
        notifications_.push_back({++notification_seq_,event,core::Value(core::Value::Object{}),principal});
        TrimNotificationsLocked();
    }
    previous=std::move(revision);
}

namespace {
std::string ResourceIndexRevision(const std::vector<McpRequestTools::Resource>& list) {
    core::Value::Array rows;
    for (const auto& item:list)
        rows.emplace_back(core::Value::Array{core::Value(item.uri),core::Value(item.name),core::Value(item.description)});
    return core::Sha256::HashPrefixedHex(mcp_detail::SerializeLineJson(core::Value(std::move(rows))));
}
} // namespace

void McpBridgeService::NotifyOperation(const core::CommonOperationSnapshot& operation,
                                         std::vector<McpNotificationRecord>* emitted) {
    using core::Value;
    McpNotificationRecord note;
    note.recipient=Recipient(operation.principal);
    note.event_type="notifications/operation/updated";
    std::lock_guard lock(mutex_);
    for (auto it=notifications_.rbegin();it!=notifications_.rend();++it) {
        if (it->recipient!=note.recipient || it->event_type!=note.event_type) continue;
        core::CommonResourceRef source;
        if (!core::common_detail::ReadStruct(it->payload,"operation",source) || source!=operation.operation) continue;
        std::string revision;
        core::u64 current{},incoming{};
        if (core::common_detail::ReadString(it->payload,"revision",revision) &&
            core::ParseRevisionU64(revision,current) && core::ParseRevisionU64(operation.revision,incoming) &&
            incoming<=current) return;
        break;
    }
    note.cursor=++notification_seq_;
    Value::Object fields{{"tool",Value(operation.tool)},{"cursor",Value(core::FormatRevisionU64(note.cursor))},
        {"operation",operation.operation.ToValue()},{"revision",Value(operation.revision)},
        {"status",Value(std::string(core::ToString(operation.status)))},
        {"adoption_stage",Value(std::string(core::ToString(operation.adoption.stage)))}};
    if (operation.status==core::OperationStatus::COMPLETED || operation.status==core::OperationStatus::FAILED ||
        operation.status==core::OperationStatus::REJECTED || operation.status==core::OperationStatus::CANCELLED)
        fields.emplace_back("succeeded",Value(operation.status==core::OperationStatus::COMPLETED));
    note.payload=Value(std::move(fields));
    notifications_.push_back(note);
    TrimNotificationsLocked();
    if (emitted) emitted->push_back(std::move(note));
}

core::Value McpBridgeService::HandleToolsCall(
        const core::Value& id,
        const core::Value& params,
        const McpRequestTools::Caller& caller,
        std::string_view effective_ver,
        std::string_view now_timestamp,
        std::vector<McpNotificationRecord>* emitted_notifications,
        const McpRequestTools& tools
    ) {
    std::string tool_name;
    const core::Value* arguments = core::Member(params, "arguments");
    if (!core::common_detail::ReadString(params, "name", tool_name) || arguments == nullptr) {
        return mcp_detail::MakeJsonRpcError(id, -32602, "tools/call requires params.name and params.arguments");
    }

    InvokeToolFn invoker;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        invoker = invoke_fn_;
    }

    if (!std::holds_alternative<core::Value::Object>(arguments->data))
        return mcp_detail::MakeJsonRpcError(id,-32602,"Tool arguments must be an object");
    const auto* metadata=core::Member(params,"_meta");
    const auto* progress=metadata?core::Member(*metadata,"progressToken"):nullptr;
    if (progress && (!RequestId(*progress) || RpcKey(*progress).size()>512))
        return mcp_detail::MakeJsonRpcError(id,-32602,"Invalid progressToken");
    const ScopedId progress_key{Recipient(caller),progress?RpcKey(*progress):std::string{}};
    if (progress && caller) {
        std::lock_guard guard(mutex_);
        if (!progress_tokens_.insert(progress_key).second)
            return mcp_detail::MakeJsonRpcError(id,-32600,"Progress token already active");
    }
    struct Release {
        std::mutex& mutex;
        std::set<ScopedId>& tokens;
        const ScopedId* key;
        ~Release() {
            if (!key) return;
            std::lock_guard guard(mutex);
            tokens.erase(*key);
        }
    } release{mutex_,progress_tokens_,progress && caller?&progress_key:nullptr};
    core::OperationProgress::Sink sink;
    std::uint64_t milestones{};
    if (progress && caller) sink=[&](std::string_view phase,std::uint64_t processed,std::uint64_t limit) {
        if (milestones>=128) return;
        using core::Value;
        McpNotificationRecord notice;
        notice.event_type="notifications/progress";
        notice.recipient=progress_key.first;
        const auto message=std::string(phase)+" · "+std::to_string(processed)+(limit?" / "+std::to_string(limit):"");
        notice.payload=Value(Value::Object{{"progressToken",*progress},
            {"progress",mcp_detail::MakeIntDecimalValue(static_cast<std::int64_t>(++milestones))},
            {"message",Value(message)},{"_meta",Value(Value::Object{{"worldloom/phase",Value(std::string(phase))},
                {"worldloom/processed",Value(core::FormatRevisionU64(processed))},
                {"worldloom/limit",Value(core::FormatRevisionU64(limit))}})}});
        {
            std::lock_guard guard(mutex_);
            notice.cursor=++notification_seq_;
            notifications_.push_back(notice);
            TrimNotificationsLocked();
        }
        if (tools.stream_progress) tools.stream_progress(notice);
        if (emitted_notifications) emitted_notifications->push_back(notice);
        if (tools.notify) tools.notify(Value(Value::Object{{"jsonrpc",Value("2.0")},{"method",Value(notice.event_type)},
            {"params",std::move(notice.payload)}}));
    };
    core::OperationProgress reporting(std::move(sink));
    std::optional<McpRequestTools::Reply> hosted;
    const auto operation=ControlledMethod(tool_name,*arguments);
    std::optional<core::CommonToolResult> managed;
    if (tools.call && caller && tools.cancellable && tools.cancellable(tool_name) &&
        ControlledOperation(operation)) {
        const ScopedId key{Recipient(caller),RpcKey(id)};
        auto body=*arguments;
        auto& fields=std::get<core::Value::Object>(body.data);
        if (!core::Member(body,"request_id") && (operation=="offer" || operation=="save"))
            return mcp_detail::MakeJsonRpcError(id,-32602,"A stable request_id is required");
        if (!core::Member(body,"request_id") && (operation=="plan" || operation=="stage"))
            fields.emplace_back("request_id",core::Value("rpc-"+core::Sha256::HashPrefixedHex(key.second).substr(7)));
        auto cancelled=std::make_shared<std::atomic_bool>(false);
        {
            std::lock_guard guard(mutex_);
            if (!active_calls_.emplace(key,cancelled).second)
                return mcp_detail::MakeJsonRpcError(id,-32600,"Request id already in use");
        }
        try {
            if (tools.started) tools.started();
            hosted=tools.call(caller,tool_name,body,now_timestamp,cancelled);
            if (!hosted && tools.workbench) managed=tools.workbench(*caller,tool_name,body,now_timestamp,std::move(cancelled));
        } catch (...) {
            std::lock_guard guard(mutex_);
            active_calls_.erase(key);
            throw;
        }
        std::lock_guard guard(mutex_);
        active_calls_.erase(key);
    } else if (tools.call) hosted=tools.call(caller,tool_name,*arguments,now_timestamp,{});
    if (!hosted && !managed && !invoker) return mcp_detail::MakeJsonRpcError(id,-32602,"Unknown tool");
    core::CommonToolResult tool_res;
    if (!hosted && !caller) {
        tool_res.error = core::CommonServiceError::Make(
            core::ServiceErrorCode::WL_AUTH_DENIED,
            "accept",
            "Missing or unrecognized MCP credential token");
    } else if (!hosted) {
        auto local=managed ? std::move(managed) : tools.workbench ?
            tools.workbench(*caller,tool_name,*arguments,now_timestamp,{}) : std::nullopt;
        tool_res=local ? std::move(*local) : invoker(tool_name,*arguments,*caller,now_timestamp);
    }
    const bool succeeded = hosted ? !hosted->is_error : tool_res.Succeeded();

    if (!hosted && caller && tool_res.operation && tool_res.operation->principal==*caller &&
        tool_name!="worldloom_get_operation" && tool_name!="worldloom_get_action_result")
        NotifyOperation(*tool_res.operation,emitted_notifications);

    auto content = hosted ? std::move(hosted->structured_content) : tool_res.ToValue();
    core::Value::Object call_res{
        {"protocolVersion", core::Value{std::string(effective_ver)}},
        {"isError", core::Value{!succeeded}},
    };
    {
        auto copy_limits=RequestLimits();
        copy_limits.max_bytes=192u*1024u;
        copy_limits.max_string_bytes=copy_limits.max_bytes;
        copy_limits.max_nodes=16384u;
        std::string encoded;
        if (core::SerializeCanonicalJson(content,encoded,nullptr,copy_limits)!=core::JsonError::NONE) {
            encoded=tool_name;
            encoded+=succeeded?" · 操作结果":" · 操作未完成";
            const auto* payload=core::Member(content,"data");
            if (!payload) payload=&content;
            if (const auto* entries=std::get_if<core::Value::Object>(&payload->data)) {
                std::size_t shown{};
                for (const auto& [key,value]:*entries) {
                    if (key.size()>96) continue;
                    if (const auto* rows=std::get_if<core::Value::Array>(&value.data)) {
                        encoded+=" · "+key+" "+std::to_string(rows->size());
                        if (++shown>=8) break;
                    }
                }
            }
            encoded+="\n完整数据见 structuredContent。";
        }
        core::Value::Object text{{"type",core::Value{"text"}},{"text",core::Value{std::move(encoded)}}};
        call_res.emplace_back("content",core::Value(core::Value::Array{core::Value(std::move(text))}));
    }
    call_res.emplace_back("structuredContent",std::move(content));
    return mcp_detail::MakeJsonRpcResult(id, core::common_detail::MakeObject(std::move(call_res)));
}

core::Value McpBridgeService::HandleResources(const core::Value& id,std::string_view method,
        const core::Value& params,const McpRequestTools::Caller& caller,const McpRequestTools& tools) {
    using core::Value;
    if (!caller) return mcp_detail::MakeJsonRpcError(id,-32001,"Authentication required");
    if (method=="resources/templates/list" || method=="prompts/list" || method=="prompts/get" ||
        method=="completion/complete") {
        const auto catalog=tools.resources(caller);
        const mcp_detail::ResourceViews choices(catalog);
        if (method=="completion/complete") return choices.Complete(id,params);
        if (method=="prompts/get") return choices.Get(id,params,caller,tools);
        TrackCatalog(Recipient(caller),"prompts",choices.Revision());
        return mcp_detail::MakeJsonRpcResult(id,choices.List(method=="resources/templates/list"));
    }
    std::string uri;
    if (method!="resources/list" && (!core::common_detail::ReadString(params,"uri",uri) || uri.empty()))
        return mcp_detail::MakeJsonRpcError(id,-32602,"Resource URI required");
    std::string channel;
    if (core::Member(params,"subscriptionId") &&
        (!core::common_detail::ReadString(params,"subscriptionId",channel) || channel.empty() || channel.size()>256))
        return mcp_detail::MakeJsonRpcError(id,-32602,"Invalid resource subscription id");
    const WatchKey key{Recipient(caller),channel,uri};
    if (method=="resources/unsubscribe") {
        std::lock_guard guard(mutex_);
        watched_resources_.erase(key);
        return mcp_detail::MakeJsonRpcResult(id,Value(Value::Object{}));
    }
    std::optional<McpRequestTools::Resource> entry;
    std::vector<McpRequestTools::Resource> entries;
    if (method=="resources/list" || !tools.lookup || !tools.lookup(caller,uri,entry)) {
        entries=tools.resources(caller);
        if (method!="resources/list") {
            const auto found=std::find_if(entries.begin(),entries.end(),[&](const auto& item){return item.uri==uri;});
            if (found!=entries.end()) entry=std::move(*found);
        }
    }
    if (method=="resources/list") {
        auto& catalog=entries;
        std::sort(catalog.begin(),catalog.end(),[](const auto& left,const auto& right){return left.uri<right.uri;});
        const auto revision=ResourceIndexRevision(catalog);
        TrackCatalog(Recipient(caller),"resources",revision);
        const auto key_prefix=core::Sha256::HashPrefixedHex(Recipient(caller)+"/"+revision)+"/";
        std::uint64_t offset{},limit=128;
        if (const auto* field=core::Member(params,"limit")) {
            const auto* size=std::get_if<core::Decimal>(&field->data);
            if (!size || !core::ParseJsonInteger(size->text,limit) || !limit || limit>256)
                return mcp_detail::MakeJsonRpcError(id,-32602,"Resource limit must be between 1 and 256");
        }
        if (core::Member(params,"cursor")) {
            std::string cursor;
            if (!core::common_detail::ReadString(params,"cursor",cursor) || !cursor.starts_with(key_prefix) ||
                !core::ParseRevisionU64(std::string_view(cursor).substr(key_prefix.size()),offset) ||
                !offset || offset>=catalog.size()) return mcp_detail::MakeJsonRpcError(id,-32602,"Resource list or identity changed");
        }
        Value::Array list;
        auto pos=static_cast<std::size_t>(offset);
        while (pos<catalog.size() && list.size()<limit) {
            const auto& item=catalog[pos++];
            list.emplace_back(Value::Object{{"uri",Value(item.uri)},{"name",Value(item.name)},
                {"description",Value(item.description)},{"mimeType",Value("application/json")},
                {"_meta",Value(Value::Object{{"worldloom/revision",Value(item.revision)}})}});
        }
        Value::Object result{{"resources",Value(std::move(list))}};
        if (pos<catalog.size()) result.emplace_back("nextCursor",Value(key_prefix+std::to_string(pos)));
        return mcp_detail::MakeJsonRpcResult(id,Value(std::move(result)));
    }
    if (!entry || entry->uri!=uri) return mcp_detail::MakeJsonRpcError(id,-32002,"Resource unavailable");
    if (method=="resources/subscribe") {
        std::lock_guard guard(mutex_);
        const auto [row,inserted]=watched_resources_.try_emplace(key,WatchState{entry->revision,++watch_sequence_});
        if (!inserted && row->second.revision!=entry->revision) {
            McpNotificationRecord notice;
            notice.event_type="notifications/resources/updated";
            notice.recipient=key.principal;
            notice.channel=channel;
            notice.cursor=++notification_seq_;
            notice.payload=Value(Value::Object{{"uri",Value(uri)},{"_meta",Value(Value::Object{
                {"worldloom/revision",Value(entry->revision)}})}});
            notifications_.push_back(std::move(notice));
            row->second={entry->revision,watch_sequence_};
            TrimNotificationsLocked();
        }
        Value::Object state{{"nextCursor",Value(core::FormatRevisionU64(notification_seq_))},
            {"_meta",Value(Value::Object{{"worldloom/revision",Value(entry->revision)}})}};
        if (!channel.empty()) {
            state.emplace_back("subscriptionId",Value(channel));
            subscriptions_.try_emplace(ScopedId{key.principal,channel},notification_seq_);
        }
        return mcp_detail::MakeJsonRpcResult(id,Value(std::move(state)));
    }
    if (method!="resources/read") return mcp_detail::MakeJsonRpcError(id,-32601,"Unknown resource operation");
    auto data=tools.read(caller,uri);
    if (!data) return mcp_detail::MakeJsonRpcError(id,-32002,"Resource unavailable or changed");
    auto text=mcp_detail::EncodeResultJson(*data);
    if (text.empty()) return mcp_detail::MakeJsonRpcError(id,-32603,"Resource exceeds the JSON document limit");
    Value::Array contents{Value(Value::Object{{"uri",Value(uri)},{"mimeType",Value("application/json")},{"text",Value(std::move(text))}})};
    return mcp_detail::MakeJsonRpcResult(id,Value(Value::Object{{"contents",Value(std::move(contents))}}));
}

void McpBridgeService::TrimNotificationsLocked() {
    constexpr std::size_t capacity=8192;
    if (notifications_.size()>capacity) {
        const auto excess=notifications_.size()-capacity;
        notifications_.erase(notifications_.begin(),notifications_.begin()+static_cast<std::ptrdiff_t>(excess));
    }
}

void McpBridgeService::UpdateResources(const McpRequestTools::Caller& caller,const McpRequestTools& tools,
                                       bool catalog,const std::string& subscription) {
    if (!caller || !tools.resources) return;
    const auto principal=Recipient(caller);
    struct Observation {
        WatchKey key;
        WatchState state;
    };
    std::vector<Observation> requested;
    {
        std::lock_guard guard(mutex_);
        for (auto it=watched_resources_.lower_bound({principal,{},{}});it!=watched_resources_.end() &&
             it->first.principal==principal;++it) {
            if (!it->first.channel.empty() && it->first.channel!=subscription) continue;
            requested.push_back({it->first,it->second});
        }
    }
    if (!catalog && requested.empty()) return;
    std::map<std::string,std::string> revisions;
    bool full=catalog || !tools.lookup;
    if (!full) {
        std::set<std::string> read;
        for (const auto& observed:requested) {
            if (!read.insert(observed.key.uri).second) continue;
            std::optional<McpRequestTools::Resource> descriptor;
            if (!tools.lookup(caller,observed.key.uri,descriptor)) {full=true;break;}
            if (descriptor) revisions.emplace(descriptor->uri,std::move(descriptor->revision));
        }
    }
    if (full) {
        auto entries=tools.resources(caller);
        if (catalog) {
            std::sort(entries.begin(),entries.end(),[](const auto& left,const auto& right){return left.uri<right.uri;});
            TrackCatalog(principal,"resources",ResourceIndexRevision(entries));
            TrackCatalog(principal,"prompts",mcp_detail::ResourceViews(entries).Revision());
        }
        revisions.clear();
        for (auto& item:entries) revisions.emplace(std::move(item.uri),std::move(item.revision));
    }
    std::lock_guard guard(mutex_);
    for (const auto& observed:requested) {
        const auto it=watched_resources_.find(observed.key);
        if (it==watched_resources_.end() || it->second.generation!=observed.state.generation ||
            it->second.revision!=observed.state.revision) continue;
        const auto current=revisions.find(observed.key.uri);
        if (current!=revisions.end() && current->second==it->second.revision) continue;
        McpNotificationRecord notice;
        notice.event_type="notifications/resources/updated";
        notice.recipient=principal;
        notice.channel=observed.key.channel;
        notice.cursor=++notification_seq_;
        core::Value::Object payload{{"uri",core::Value(observed.key.uri)}};
        if (current!=revisions.end()) payload.emplace_back("_meta",core::Value(core::Value::Object{
            {"worldloom/revision",core::Value(current->second)}}));
        notice.payload=core::Value(std::move(payload));
        notifications_.push_back(std::move(notice));
        if (current==revisions.end()) watched_resources_.erase(it);
        else it->second.revision=current->second;
    }
    TrimNotificationsLocked();
}

core::Value McpBridgeService::HandleSubscriptionsListen(
        const core::Value& id,const core::Value& params,const McpRequestTools::Caller& caller,
        std::string_view effective_ver,const McpRequestTools& tools) {
    using core::Value;
    if (!caller) {
        core::CommonToolResult denied;
        denied.error=core::CommonServiceError::Make(core::ServiceErrorCode::WL_AUTH_DENIED,
            "accept","Authentication required for subscriptions/listen");
        return mcp_detail::MakeJsonRpcResult(id,Value(Value::Object{
            {"protocolVersion",Value(std::string(effective_ver))},{"isError",Value(true)},{"structuredContent",denied.ToValue()}}));
    }
    std::string sub_id,explicit_cursor;
    if (core::Member(params,"subscriptionId") && (!core::common_detail::ReadString(params,"subscriptionId",sub_id) ||
        sub_id.empty() || sub_id.size()>256)) return mcp_detail::MakeJsonRpcError(id,-32602,"Invalid subscription id");
    std::uint64_t after{};
    const bool explicit_start=core::Member(params,"afterCursor")!=nullptr;
    if (explicit_start && (!core::common_detail::ReadString(params,"afterCursor",explicit_cursor) ||
        !core::ParseRevisionU64(explicit_cursor,after))) return mcp_detail::MakeJsonRpcError(id,-32602,"Invalid cursor");
    const auto* token=core::Member(params,"progressToken");
    if (token && (!RequestId(*token) || RpcKey(*token).size()>512))
        return mcp_detail::MakeJsonRpcError(id,-32602,"Invalid progress token");
    std::set<std::string,std::less<>> filters;
    if (const auto* events=core::Member(params,"events")) {
        const auto* list=std::get_if<Value::Array>(&events->data);
        if (!list || list->empty() || list->size()>32) return mcp_detail::MakeJsonRpcError(id,-32602,"Expected one to 32 event types");
        for (const auto& item:*list) {
            const auto* event=std::get_if<std::string>(&item.data);
            if (!event || !event->starts_with("notifications/") || event->size()>160)
                return mcp_detail::MakeJsonRpcError(id,-32602,"Invalid notification method");
            filters.insert(*event);
        }
    }
    const auto accepts=[&](std::string_view event){return filters.empty() || filters.contains(event);};
    bool current=false;
    if (core::Member(params,"startAtCurrent") && (!core::common_detail::ReadBool(params,"startAtCurrent",current) ||
        (current && explicit_start))) return mcp_detail::MakeJsonRpcError(id,-32602,"Specify only one initial position");
    std::uint64_t limit=256;
    if (const auto* raw=core::Member(params,"limit")) {
        const auto* count=std::get_if<core::Decimal>(&raw->data);
        if (!count || !core::ParseJsonInteger(count->text,limit) || !limit || limit>256)
            return mcp_detail::MakeJsonRpcError(id,-32602,"Notification limit must be between 1 and 256");
    }
    const auto principal=Recipient(caller);
    const bool resources=accepts("notifications/resources/list_changed") || accepts("notifications/prompts/list_changed");
    if (!token && (resources || accepts("notifications/resources/updated"))) UpdateResources(caller,tools,resources,sub_id);
    if (!token && tools.tool_revision && accepts("notifications/tools/list_changed"))
        TrackCatalog(principal,"tools",tools.tool_revision(caller));
    std::vector<McpNotificationRecord> pending;
    std::uint64_t latest{};
    bool expired=false,more=false;
    {
        std::lock_guard guard(mutex_);
        if (sub_id.empty()) sub_id="sub-"+std::to_string(++subscription_seq_);
        const ScopedId key{principal,sub_id};
        if (!explicit_start && subscriptions_.contains(key)) after=subscriptions_.at(key);
        SyncKernelNotificationsLocked();
        TrimNotificationsLocked();
        if (current) after=notification_seq_;
        if (after>notification_seq_) return mcp_detail::MakeJsonRpcError(id,-32602,"Cursor exceeds current boundary");
        expired=!notifications_.empty() && after<notifications_.front().cursor-1;
        latest=after;
        for (const auto& note:notifications_) {
            if (note.cursor<=after) continue;
            latest=note.cursor;
            if (!accepts(note.event_type) || (!note.recipient.empty() && note.recipient!=principal) ||
                (!note.channel.empty() && note.channel!=sub_id)) continue;
            if (token) {
                const auto* requested=core::Member(note.payload,"progressToken");
                if (note.event_type!="notifications/progress" || !requested || *requested!=*token) continue;
            }
            pending.push_back(note);
            if (pending.size()>=limit) break;
        }
        more=latest<notification_seq_;
        auto& cursor=subscriptions_[key];
        cursor=std::max(cursor,latest);
    }
    Value::Array notes;
    for (const auto& note:pending) {
        if (note.event_type=="notifications/worldloom/studio" &&
            (!tools.studio_events || !tools.studio_events(caller,note.payload))) continue;
        if (note.event_type=="notifications/world/event" && tools.visible_world) {
            std::string key;
            (void)core::common_detail::ReadString(note.payload,"worldKey",key);
            if (!tools.visible_world(caller,key)) continue;
            if (!tools.author_events || !tools.author_events(caller,key)) {
                const auto* revision=core::Member(note.payload,"revision");
                if (!revision) continue;
                notes.emplace_back(Value::Object{{"cursor",Value(core::FormatRevisionU64(note.cursor))},
                    {"event",Value(note.event_type)},{"payload",Value(Value::Object{
                        {"worldKey",Value(key)},{"revision",*revision}})}});
                continue;
            }
        }
        notes.emplace_back(Value::Object{{"cursor",Value(core::FormatRevisionU64(note.cursor))},
            {"event",Value(note.event_type)},{"payload",note.payload}});
    }
    return mcp_detail::MakeJsonRpcResult(id,Value(Value::Object{
        {"subscriptionId",Value(sub_id)},{"nextCursor",Value(core::FormatRevisionU64(latest))},
        {"resyncRequired",Value(expired)},{"hasMore",Value(more)},{"notifications",Value(std::move(notes))}}));
}

void McpBridgeService::SyncKernelNotificationsLocked() {
    if (kernel_event_source_ != nullptr) {
        for (const auto& ev : kernel_event_source_->GetEventsAfter(last_kernel_event_rev_)) {
            McpNotificationRecord note;
            note.cursor = ++notification_seq_;
            note.event_type = "notifications/world/event";
            core::Value::Object payload{
                {"eventId", core::Value{core::FormatRevisionU64(ev.event_id)}},
                {"revision", core::Value{core::FormatRevisionU64(ev.revision)}},
                {"actionId", core::Value{core::FormatRevisionU64(ev.action_id)}},
                {"mutationCount", core::Value{core::FormatRevisionU64(ev.mutation_count)}},
            };
            note.payload = core::common_detail::MakeObject(std::move(payload));
            notifications_.push_back(std::move(note));
            if (ev.revision > last_kernel_event_rev_) last_kernel_event_rev_ = ev.revision;
        }
    }
    for (auto& [world_key, src] : kernel_event_sources_) {
        if (src.runtime == nullptr) continue;
        for (const auto& ev : src.runtime->GetEventsAfter(src.last_rev)) {
            McpNotificationRecord note;
            note.cursor = ++notification_seq_;
            note.event_type = "notifications/world/event";
            core::Value::Object payload{
                {"worldKey", core::Value{world_key}},
                {"eventId", core::Value{core::FormatRevisionU64(ev.event_id)}},
                {"revision", core::Value{core::FormatRevisionU64(ev.revision)}},
                {"actionId", core::Value{core::FormatRevisionU64(ev.action_id)}},
                {"ruleId", core::Value{core::FormatRevisionU64(ev.rule_id)}},
                {"mutationCount", core::Value{core::FormatRevisionU64(ev.mutation_count)}},
            };
            note.payload = core::common_detail::MakeObject(std::move(payload));
            notifications_.push_back(std::move(note));
            if (ev.revision > src.last_rev) src.last_rev = ev.revision;
        }
    }
}

std::string McpStdioTransport::ProcessLine(
        std::string_view line,
        std::optional<std::string_view> auth_token,
        std::ostream* err_out,
        std::string_view now_timestamp) {
    return bridge_.ProcessJsonRpcText(
        line, auth_token, kMcpBaselineProtocolVersion, now_timestamp, err_out);
}

std::size_t McpStdioTransport::ServeStream(
        std::istream& in,
        std::ostream& out,
        std::ostream& err,
        std::optional<std::string_view> auth_token,
        std::string_view now_timestamp) {
    std::size_t handled=0;
    std::string line;
    std::mutex output_mutex;
    const auto send=[&](const core::Value& response) {
        const auto text=EncodeResponse(response);
        if (text.empty()) return;
        std::lock_guard guard(output_mutex);
        out << text << '\n' << std::flush;
    };
    const auto dispatch=[&](core::Value request,McpRequestTools tools) {
        tools.notify=send;
        try {
            send(bridge_.Dispatch(request,auth_token,kMcpBaselineProtocolVersion,
                                  bridge_.ResolveTimestamp(now_timestamp),nullptr,tools));
        } catch (const std::exception&) {
            if (const auto* id=core::Member(request,"id"))
                send(mcp_detail::MakeJsonRpcError(*id,-32603,"MCP request failed"));
        }
    };
    std::vector<std::future<void>> active;
    constexpr std::size_t max_workers=8;
    while (std::getline(in,line)) {
        if (!line.empty() && line.back()=='\r') line.pop_back();
        if (line.empty()) continue;
        ++handled;
        core::Value request;
        core::JsonDiagnostic issue;
        if (core::ParseJson(line,request,&issue,RequestLimits())!=core::JsonError::NONE) {
            err << "[mcp-bridge] invalid JSON request\n";
            send(mcp_detail::MakeJsonRpcError(core::Value{},-32700,"JSON parse error"));
            continue;
        }
        std::function<McpRequestTools()> factory;
        {
            std::lock_guard guard(bridge_.mutex_);
            factory=bridge_.tools_factory_;
        }
        auto tools=factory ? factory() : McpRequestTools{};
        std::string method,name;
        const auto* params=core::Member(request,"params");
        const auto* args=params ? core::Member(*params,"arguments") : nullptr;
        const auto* id=core::Member(request,"id");
        const bool controlled=id && args && tools.cancellable &&
            core::common_detail::ReadString(request,"method",method) && method=="tools/call" &&
            core::common_detail::ReadString(*params,"name",name) && tools.cancellable(name) &&
            ControlledOperation(ControlledMethod(name,*args));
        if (!controlled) {
            dispatch(std::move(request),std::move(tools));
            continue;
        }
        std::erase_if(active,[](const std::future<void>& worker) {
            return worker.wait_for(std::chrono::seconds(0))==std::future_status::ready;
        });
        if (active.size()>=max_workers) {
            send(mcp_detail::MakeJsonRpcError(*id,-32000,"Too many concurrent Agent requests"));
            continue;
        }
        // Read the next line as soon as cancellation is addressable, including
        // when the client writes a request and a cancellation in a single flush.
        std::promise<void> started;
        auto ready=started.get_future();
        auto gate=std::make_shared<std::promise<void>>(std::move(started));
        tools.started=[gate] {gate->set_value();};
        gate.reset();
        active.emplace_back(std::async(std::launch::async,
            [&dispatch,request=std::move(request),tools=std::move(tools)]() mutable {
                dispatch(std::move(request),std::move(tools));
            }));
        ready.wait();
    }
    for (auto& worker:active) worker.get();
    return handled;
}

namespace {
using core::Value;
Value ClientMessage(std::string_view method,Value::Object parameters,std::string_view version,
                    const Value& id=Value{},const std::string& principal={}) {
    Value::Object metadata;
    const auto meta=std::find_if(parameters.begin(),parameters.end(),[](const auto& e){return e.first=="_meta";});
    if (meta!=parameters.end()) {
        if (auto* fields=std::get_if<Value::Object>(&meta->second.data)) metadata=std::move(*fields);
        else return {};
        parameters.erase(meta);
    }
    const auto put=[&](const std::string& key,Value value,bool replace=true) {
        for (auto& [existing,item]:metadata) if (existing==key) {
            if (replace) item=std::move(value);
            return;
        }
        metadata.emplace_back(key,std::move(value));
    };
    put("io.modelcontextprotocol/protocolVersion",Value(std::string(version)));
    put("io.modelcontextprotocol/clientCapabilities",Value(Value::Object{}),false);
    if (!principal.empty()) put("authorizationToken",Value(principal));
    parameters.emplace_back("_meta",Value(std::move(metadata)));
    Value::Object envelope{{"jsonrpc",Value("2.0")},{"method",Value(std::string(method))},{"params",Value(std::move(parameters))}};
    if (RequestId(id)) envelope.emplace_back("id",id);
    return Value(std::move(envelope));
}

bool ReplyFor(const Value& response,const Value& request_id) {
    const auto* version=core::Member(response,"jsonrpc");
    const auto* id=core::Member(response,"id");
    return version && *version==Value("2.0") && id && *id==request_id &&
        bool(core::Member(response,"result"))!=bool(core::Member(response,"error"));
}

Value::Object ListenParams(std::string id,std::string cursor) {
    Value::Object parameters;
    if (!id.empty()) parameters.emplace_back("subscriptionId",Value(std::move(id)));
    if (!cursor.empty()) parameters.emplace_back("afterCursor",Value(std::move(cursor)));
    return parameters;
}

bool ReadClientFrame(std::istream& input,std::string& line) {
    const auto limit=mcp_detail::ResultLimits().max_bytes;
    for (;;) {
        line.clear();
        char c;
        while (input.get(c)) {
            if (c=='\n') break;
            if (line.size()>=limit) return false;
            line.push_back(c);
        }
        if (!line.empty() && line.back()=='\r') line.pop_back();
        if (!line.empty()) return true;
        if (!input) return false;
    }
}
} // namespace

core::Value McpStdioClient::SendRawRpc(const core::Value& rpc_request) {
    const auto* id=core::Member(rpc_request,"id");
    const auto payload=mcp_detail::SerializeLineJson(rpc_request);
    const auto failure=[&](std::string message) {
        return mcp_detail::MakeJsonRpcError(id?*id:Value{},-32000,std::move(message));
    };
    if (payload.empty() || (id && !RequestId(*id))) return failure("Invalid RPC request");
    // One synchronous exchange owns the read side. Cancellation notifications
    // use only the write lock and can be sent while the server is computing.
    std::unique_lock read_lock(request_mutex_,std::defer_lock);
    if (id) read_lock.lock();
    std::istringstream embedded;
    std::istream* input=incoming_;
    if (transport_) {
        std::istringstream source(payload+"\n");
        std::ostringstream result,diagnostics;
        (void)transport_->ServeStream(source,result,diagnostics,auth_token_);
        if (!id) return {};
        last_stderr_=diagnostics.str();
        embedded.str(result.str());
        input=&embedded;
    } else {
        if (!outgoing_ || !input) return failure("Missing stdio endpoint");
        std::lock_guard write_lock(write_mutex_);
        if (!(*outgoing_<<payload<<'\n'<<std::flush)) return failure("Could not write the RPC request");
        if (!id) return {};
        last_stderr_.clear();
    }
    last_stdout_.clear();
    std::string line;
    while (ReadClientFrame(*input,line)) {
        Value response;
        if (core::ParseJson(line,response,nullptr,mcp_detail::ResultLimits())!=core::JsonError::NONE)
            return failure("Invalid JSON-RPC frame");
        if (core::Member(response,"id")) {
            if (!ReplyFor(response,*id)) return failure("Unmatched JSON-RPC response");
            last_stdout_=line+"\n";
            return response;
        }
        std::string method,version;
        if (!core::common_detail::ReadString(response,"method",method) || !method.starts_with("notifications/") ||
            !core::common_detail::ReadString(response,"jsonrpc",version) || version!="2.0")
            return failure("Invalid JSON-RPC notification");
        if (receive_) receive_(response);
    }
    return failure("Stdio closed before the matching reply");
}

core::Value McpStdioClient::Request(std::string_view method,core::Value::Object params,std::string_view version) {
    const auto id=mcp_detail::MakeIntDecimalValue(static_cast<std::int64_t>(++seq_));
    auto request=ClientMessage(method,std::move(params),version,id,transport_?std::string{}:auth_token_);
    if (!core::Member(request,"id")) return mcp_detail::MakeJsonRpcError(id,-32602,"Invalid request metadata");
    return SendRawRpc(request);
}

bool McpStdioClient::Notify(std::string_view method,core::Value::Object params) {
    if (!method.starts_with("notifications/")) return false;
    auto message=ClientMessage(method,std::move(params),kMcpBaselineProtocolVersion,{},transport_?std::string{}:auth_token_);
    return core::Member(message,"method") && !core::Member(SendRawRpc(message),"error");
}

bool McpStdioClient::Cancel(const core::Value& request_id,std::string reason) {
    if (!RequestId(request_id)) return false;
    Value::Object fields{{"requestId",request_id}};
    if (!reason.empty()) fields.emplace_back("reason",Value(std::move(reason)));
    return Notify("notifications/cancelled",std::move(fields));
}

core::Value McpStdioClient::Discover(std::string_view protocol_version) {
    return Request("server/discover",{},protocol_version);
}

core::Value McpStdioClient::ListTools() {
    return Request("tools/list");
}

core::Value McpStdioClient::CallTool(std::string_view name,const core::Value& args,std::string_view version) {
    return Request("tools/call",{{"name",Value(std::string(name))},{"arguments",args}},version);
}

core::Value McpStdioClient::ListenSubscription(std::string id,std::string cursor) {
    return Request("subscriptions/listen",ListenParams(std::move(id),std::move(cursor)));
}

McpStreamableHttpTransport::McpStreamableHttpTransport(McpBridgeService& bridge,std::string endpoint)
    : bridge_(bridge),endpoint_(std::move(endpoint)) {
    allowed_origins_ = {"http://localhost", "http://127.0.0.1", "https://localhost"};
}

namespace {
std::string EncodeNotification(const McpNotificationRecord& note) {
    const core::Value body(core::Value::Object{{"jsonrpc",core::Value("2.0")},{"method",core::Value(note.event_type)},
        {"params",note.payload}});
    return "event: notification\nid: "+core::FormatRevisionU64(note.cursor)+"\ndata: "+
        mcp_detail::SerializeLineJson(body)+"\n\n";
}

bool AcceptsEvents(std::string_view accept) {
    while (!accept.empty()) {
        const auto end=accept.find(',');
        const auto value=mcp_detail::ToLowerAscii(accept.substr(0,end));
        std::string_view part(value);
        const auto trim=[](std::string_view text) {
            while (!text.empty() && (text.front()==' ' || text.front()=='\t')) text.remove_prefix(1);
            while (!text.empty() && (text.back()==' ' || text.back()=='\t')) text.remove_suffix(1);
            return text;
        };
        if (trim(part.substr(0,part.find(';')))=="text/event-stream") {
            bool enabled=true;
            while (!part.empty()) {
                const auto at=part.find(';');
                if (at==part.npos) break;
                part.remove_prefix(at+1);
                auto field=trim(part.substr(0,part.find(';')));
                if (!field.starts_with("q=")) continue;
                field.remove_prefix(2);
                double weight{};
                const auto* last=field.data()+field.size();
                const auto [ptr,status]=std::from_chars(field.data(),last,weight);
                enabled=status==std::errc{} && ptr==last && weight>0 && weight<=1;
            }
            if (enabled) return true;
        }
        if (end==accept.npos) break;
        accept.remove_prefix(end+1);
    }
    return false;
}

bool SendLoopback(std::intptr_t handle,std::string_view data) {
    while (!data.empty()) {
        const auto count=static_cast<int>((std::min)(data.size(),std::size_t{65536}));
#ifdef _WIN32
        const auto sent=::send(static_cast<SOCKET>(handle),data.data(),count,0);
#else
#ifdef MSG_NOSIGNAL
        constexpr int flags=MSG_NOSIGNAL;
#else
        constexpr int flags=0;
#endif
        const auto sent=::send(static_cast<int>(handle),data.data(),static_cast<std::size_t>(count),flags);
#endif
        if (sent<=0) return false;
        data.remove_prefix(static_cast<std::size_t>(sent));
    }
    return true;
}
} // namespace

void McpStreamableHttpTransport::SetAllowedOrigins(std::set<std::string> origins) {
    std::lock_guard<std::mutex> lock(mutex_);
    allowed_origins_ = std::move(origins);
}

McpHttpResponse McpStreamableHttpTransport::HandleHttpRequest(const McpHttpRequest& req) {
    std::function<McpRequestTools()> factory;
    {
        std::lock_guard guard(bridge_.mutex_);
        factory=bridge_.tools_factory_;
    }
    return HandleHttpRequest(req,factory ? factory() : McpRequestTools{});
}

McpHttpResponse McpStreamableHttpTransport::HandleHttpRequest(const McpHttpRequest& req, const McpRequestTools& tools) {
    if (mcp_detail::ToLowerAscii(req.method) != "post" || req.path != endpoint_) {
        return McpHttpResponse{405, "Method Not Allowed", {{"Content-Type", "application/json"}},
                               "{\"error\":\"POST to the selected MCP endpoint required\"}"};
    }

    if (const auto origin = mcp_detail::FindHeaderCaseInsensitive(req.headers, "Origin")) {
        std::lock_guard<std::mutex> lock(mutex_);
        const auto host=mcp_detail::FindHeaderCaseInsensitive(req.headers,"Host");
        const bool same_site=host && (*origin=="http://"+*host || *origin=="https://"+*host);
        if (!origin->empty() && !same_site && !allowed_origins_.contains(*origin)) {
            return McpHttpResponse{
                403, "Forbidden", {{"Content-Type", "application/json"}},
                "{\"error\":\"Origin not allowed\",\"code\":\"WL_AUTH_DENIED\"}"};
        }
    }

    std::string transport_ver{kMcpBaselineProtocolVersion};
    if (const auto hdr_ver = mcp_detail::FindHeaderCaseInsensitive(req.headers, "MCP-Protocol-Version")) {
        if (!bridge_.IsVersionSupported(*hdr_ver)) {
            return McpHttpResponse{
                400, "Bad Request", {{"Content-Type", "application/json"}},
                "{\"error\":\"Unsupported MCP-Protocol-Version header\",\"code\":\"WL_PROTOCOL_UNSUPPORTED\"}"};
        }
        transport_ver = *hdr_ver;
    }

    core::Value parsed_req;
    core::JsonDiagnostic jdiag;
    if (core::ParseJson(req.body, parsed_req, &jdiag,RequestLimits()) != core::JsonError::NONE) {
        return McpHttpResponse{
            400, "Bad Request", {{"Content-Type", "application/json"}},
            mcp_detail::SerializeLineJson(
                mcp_detail::MakeJsonRpcError(core::Value{}, -32700, "Invalid JSON: " + jdiag.message))};
    }

    if (const core::Value* p = core::Member(parsed_req, "params")) {
        if (const core::Value* meta = core::Member(*p, "_meta")) {
            std::string meta_v;
            if (core::common_detail::ReadString(*meta, "io.modelcontextprotocol/protocolVersion", meta_v) &&
                mcp_detail::FindHeaderCaseInsensitive(req.headers, "MCP-Protocol-Version").has_value() &&
                meta_v != transport_ver) {
                return McpHttpResponse{
                    400, "Bad Request", {{"Content-Type", "application/json"}},
                    "{\"error\":\"MCP-Protocol-Version header disagrees with body _meta\",\"code\":\"WL_PROTOCOL_UNSUPPORTED\"}"};
            }
        }
    }

    std::optional<std::string> bearer;
    if (const auto auth_hdr = mcp_detail::FindHeaderCaseInsensitive(req.headers, "Authorization")) {
        constexpr std::string_view prefix = "Bearer ";
        if (auth_hdr->rfind(prefix, 0) == 0) {
            bearer = auth_hdr->substr(prefix.size());
        }
    }

    const auto accept=mcp_detail::FindHeaderCaseInsensitive(req.headers,"Accept");
    const bool wants_sse=accept && AcceptsEvents(*accept);
    auto active=tools;
    if (wants_sse && req.stream_event) {
        active.stream_progress=[&](const McpNotificationRecord& note) {
            (void)req.stream_event(EncodeNotification(note));
            if (tools.stream_progress) tools.stream_progress(note);
        };
    }
    std::vector<McpNotificationRecord> emitted;
    const auto now_ts=bridge_.ResolveTimestamp("");
    core::Value result;
    try {
        result=bridge_.Dispatch(parsed_req,bearer?std::optional<std::string_view>(*bearer):std::nullopt,
            transport_ver,now_ts,wants_sse?&emitted:nullptr,active);
    } catch (const std::exception&) {
        const auto* id=core::Member(parsed_req,"id");
        if (!id) return {202,"Accepted",{},{}};
        result=mcp_detail::MakeJsonRpcError(*id,-32603,"The service interrupted this request");
    }
    if (std::holds_alternative<std::monostate>(result.data)) return {202,"Accepted",{},{}};
    auto response=EncodeResponse(result);
    if (wants_sse) {
        std::string events;
        for (const auto& note:emitted) {
            if (req.stream_event && note.event_type=="notifications/progress") continue;
            events+=EncodeNotification(note);
        }
        events.reserve(events.size()+response.size()+32u);
        events+="event: message\ndata: ";
        events+=response;
        events+="\n\n";
        return {200,"OK",{{"Content-Type","text/event-stream"},{"Cache-Control","no-store"}},std::move(events)};
    }
    return {200,"OK",{{"Content-Type","application/json"},{"Cache-Control","no-store"}},std::move(response)};
}

McpLoopbackHttpServer::McpLoopbackHttpServer(McpStreamableHttpTransport& transport)
    : server_(std::make_unique<WorldHttpWsServer>()) {
    server_->SetMcpTransport(&transport);
}

McpLoopbackHttpServer::~McpLoopbackHttpServer() = default;

bool McpLoopbackHttpServer::Start(std::string_view host,std::uint16_t port) {
    return server_->IsRunning() || server_->Start(host,port);
}

void McpLoopbackHttpServer::Stop() { server_->Stop(); }
std::uint16_t McpLoopbackHttpServer::Port() const noexcept { return server_->BoundPort(); }

McpStreamableHttpClient::McpStreamableHttpClient(
        McpStreamableHttpTransport& transport,
        std::string auth_token,
        std::string origin): transport_(transport), auth_token_(std::move(auth_token)), origin_(std::move(origin)) {}

McpHttpResponse McpStreamableHttpClient::PostJson(
        const core::Value& rpc_req,
        bool accept_sse,
        std::string_view mcp_protocol_header,
        std::optional<std::uint16_t> loopback_port) const {
    McpHttpRequest req;
    req.method = "POST";
    req.path = "/mcp";
    req.headers.emplace("Content-Type", "application/json");
    req.headers.emplace("Accept", accept_sse ? "application/json, text/event-stream" : "application/json");
    if (!mcp_protocol_header.empty()) {
        req.headers.emplace("MCP-Protocol-Version", std::string(mcp_protocol_header));
    }
    if (!origin_.empty()) req.headers.emplace("Origin", origin_);
    if (!auth_token_.empty()) req.headers.emplace("Authorization", "Bearer " + auth_token_);
    req.body = mcp_detail::SerializeLineJson(rpc_req);

    if (loopback_port) {
        return SendOverLoopbackTcp("127.0.0.1", *loopback_port, req);
    }
    return transport_.HandleHttpRequest(req);
}

bool McpStreamableHttpClient::ExtractRpcFromResponse(
        const McpHttpResponse& http_resp,
        core::Value& out_rpc_resp,
        std::vector<McpSseEvent>* out_sse_events) const {
    if (http_resp.status_code != 200) return false;
    const auto ct = mcp_detail::FindHeaderCaseInsensitive(http_resp.headers, "Content-Type");
    if (ct && mcp_detail::ToLowerAscii(*ct).find("text/event-stream") != std::string::npos) {
        auto events = mcp_detail::ParseSseStream(http_resp.body);
        bool found=false;
        for (const auto& event:events) {
            if (event.data.empty()) continue;
            Value message;
            if (core::ParseJson(event.data,message,nullptr,mcp_detail::ResultLimits())!=core::JsonError::NONE) return false;
            const auto* id=core::Member(message,"id");
            if (!id) continue;
            if (found || !ReplyFor(message,*id)) return false;
            found=true;
            out_rpc_resp=std::move(message);
        }
        if (out_sse_events) *out_sse_events=std::move(events);
        return found;
    }
    if (out_sse_events) out_sse_events->clear();
    if (core::ParseJson(http_resp.body,out_rpc_resp,nullptr,mcp_detail::ResultLimits())!=core::JsonError::NONE) return false;
    const auto* id=core::Member(out_rpc_resp,"id");
    return id && ReplyFor(out_rpc_resp,*id);
}

core::Value McpStreamableHttpClient::Request(std::string_view method,Value::Object params,bool accept_sse,
        std::string_view protocol_version,std::vector<McpSseEvent>* out_sse_events,
        std::optional<std::uint16_t> loopback_port) {
    const auto id=mcp_detail::MakeIntDecimalValue(static_cast<std::int64_t>(++seq_));
    const auto message=ClientMessage(method,std::move(params),protocol_version,id);
    if (!core::Member(message,"id")) return mcp_detail::MakeJsonRpcError(id,-32602,"Invalid request metadata");
    const auto response=PostJson(message,accept_sse,protocol_version,loopback_port);
    Value parsed;
    if (!ExtractRpcFromResponse(response,parsed,out_sse_events) || !ReplyFor(parsed,id))
        return mcp_detail::MakeJsonRpcError(id,-32000,"No matching MCP response",Value(Value::Object{
            {"httpStatus",mcp_detail::MakeIntDecimalValue(response.status_code)}}));
    return parsed;
}

bool McpStreamableHttpClient::Notify(std::string_view method,Value::Object params,
                                     std::optional<std::uint16_t> loopback_port) {
    if (!method.starts_with("notifications/")) return false;
    const auto message=ClientMessage(method,std::move(params),kMcpBaselineProtocolVersion);
    return core::Member(message,"method") &&
        PostJson(message,false,kMcpBaselineProtocolVersion,loopback_port).status_code==202;
}

core::Value McpStreamableHttpClient::CallTool(std::string_view name,const core::Value& arguments,
        bool accept_sse,std::string_view version,std::vector<McpSseEvent>* events,std::optional<std::uint16_t> port) {
    return Request("tools/call",{{"name",Value(std::string(name))},{"arguments",arguments}},accept_sse,version,events,port);
}

core::Value McpStreamableHttpClient::ListenSubscription(std::string sub_id,std::string after_cursor,
                                                        std::optional<std::uint16_t> loopback_port) {
    return Request("subscriptions/listen",ListenParams(std::move(sub_id),std::move(after_cursor)),
                   false,kMcpBaselineProtocolVersion,nullptr,loopback_port);
}

McpHttpResponse McpStreamableHttpClient::SendOverLoopbackTcp(
        std::string_view host,
        std::uint16_t port,
        const McpHttpRequest& req
    ) {
    McpHttpResponse fail{503, "Service Unavailable", {}, {}};
#ifdef _WIN32
    WSADATA wsa{};
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) return fail;
    struct WsaGuard {
        ~WsaGuard() { WSACleanup(); }
    } wsa_guard;
    SOCKET fd = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (fd == INVALID_SOCKET) return fail;
#else
    int fd = ::socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return fail;
#endif
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    if (::inet_pton(AF_INET, std::string(host).c_str(), &addr.sin_addr) != 1 ||
        ::connect(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) {
#ifdef _WIN32
        ::closesocket(fd);
#else
        ::close(fd);
#endif
        return fail;
    }
    std::ostringstream wire;
    wire << req.method << " " << req.path << " HTTP/1.1\r\n";
    wire << "Host: " << host << ":" << port << "\r\n";
    for (const auto& [k, v] : req.headers) wire << k << ": " << v << "\r\n";
    wire << "Content-Length: " << req.body.size() << "\r\nConnection: close\r\n\r\n";
    wire << req.body;
    const std::string wire_str = wire.str();
    if (!SendLoopback(static_cast<std::intptr_t>(fd),wire_str)) {
#ifdef _WIN32
        ::closesocket(fd);
#else
        ::close(fd);
#endif
        return fail;
    }
    std::string raw;
    char buf[4096];
    const auto maximum=mcp_detail::ResultLimits().max_bytes+8u*1024u*1024u;
    while (true) {
#ifdef _WIN32
        const int n = ::recv(fd, buf, sizeof(buf), 0);
#else
        const ssize_t n = ::recv(fd, buf, sizeof(buf), 0);
#endif
        if (n <= 0) break;
        if (raw.size()+static_cast<std::size_t>(n)>maximum) {
            raw.clear();
            break;
        }
        raw.append(buf, static_cast<std::size_t>(n));
    }
#ifdef _WIN32
    ::closesocket(fd);
#else
    ::close(fd);
#endif
    const auto sep = raw.find("\r\n\r\n");
    if (sep == std::string::npos) return fail;
    McpHttpResponse out;
    std::istringstream hs(raw.substr(0, sep));
    std::string status_line, proto;
    if (std::getline(hs, status_line)) {
        std::istringstream sls(status_line);
        sls >> proto >> out.status_code;
        std::getline(sls, out.status_text);
        while (!out.status_text.empty() &&
               (out.status_text.front() == ' ' || out.status_text.back() == '\r')) {
            if (out.status_text.front() == ' ') out.status_text.erase(out.status_text.begin());
            if (!out.status_text.empty() && out.status_text.back() == '\r') out.status_text.pop_back();
        }
    }
    std::string hl;
    while (std::getline(hs, hl)) {
        if (!hl.empty() && hl.back() == '\r') hl.pop_back();
        const auto colon = hl.find(':');
        if (colon != std::string::npos) {
            std::string k = hl.substr(0, colon);
            std::string v = hl.substr(colon + 1);
            while (!v.empty() && v.front() == ' ') v.erase(v.begin());
            out.headers.insert_or_assign(std::move(k), std::move(v));
        }
    }
    out.body = raw.substr(sep + 4);
    return out;
}

} // namespace worldloom::external
