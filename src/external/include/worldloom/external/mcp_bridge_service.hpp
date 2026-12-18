#pragma once

#include <worldloom/core/common_schema.hpp>
#include <worldloom/core/json.hpp>
#include <worldloom/core/service_operations.hpp>
#include <worldloom/core/sha256.hpp>
#include <worldloom/core/value.hpp>
#include <worldloom/kernel/world_runtime.hpp>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <compare>
#include <cstdint>
#include <cstring>
#include <functional>
#include <istream>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <ostream>
#include <set>
#include <sstream>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

namespace worldloom::external {

inline constexpr std::string_view kMcpBaselineProtocolVersion = "2026-07-28";

struct McpNotificationRecord {
    std::uint64_t cursor{0};
    std::string event_type{"notifications/operation/updated"};
    core::Value payload{};
    std::string recipient{};
    std::string channel{};
};

struct McpHttpRequest {
    std::string method{"POST"};
    std::string path{"/mcp"};
    std::map<std::string, std::string> headers{};
    std::string body{};
    std::function<bool(std::string_view)> stream_event{};
};

struct McpHttpResponse {
    int status_code{200};
    std::string status_text{"OK"};
    std::map<std::string, std::string> headers{};
    std::string body{};
};

struct McpSseEvent {
    std::string event{};
    std::optional<std::string> id{};
    std::string data{};
};

namespace mcp_detail {

// Defer the HTTP header until the first in-flight event. A normal response
// can still carry a status and a content length when no event was published.
class StreamReply {
    std::function<bool(std::string_view)> send_;
    bool open_{},failed_{};
public:
    explicit StreamReply(std::function<bool(std::string_view)> send):send_(std::move(send)) {}
    bool Event(std::string_view data) {
        if (failed_) return false;
        if (!open_) {
            open_=true;
            if (!send_("HTTP/1.1 200 OK\r\nContent-Type: text/event-stream; charset=utf-8\r\n"
                        "Cache-Control: no-store\r\nX-Accel-Buffering: no\r\nConnection: close\r\n\r\n")) {
                failed_=true;
                return false;
            }
        }
        failed_=!send_(data);
        return !failed_;
    }
    bool Finish(const McpHttpResponse& response) {
        if (failed_) return false;
        if (open_) return response.status_code==200 && send_(response.body);
        std::ostringstream header;
        header<<"HTTP/1.1 "<<response.status_code<<" "<<response.status_text<<"\r\n";
        for (const auto& [key,value]:response.headers) header<<key<<": "<<value<<"\r\n";
        header<<"Content-Length: "<<response.body.size()<<"\r\nConnection: close\r\n\r\n";
        return send_(header.str()) && send_(response.body);
    }
};

[[nodiscard]] inline std::string ToLowerAscii(std::string_view text) {
    std::string out(text);
    for (char& ch : out) {
        ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    }
    return out;
}

[[nodiscard]] inline std::optional<std::string> FindHeaderCaseInsensitive(
    const std::map<std::string, std::string>& headers,
    std::string_view target_name
) {
    const std::string target_low = ToLowerAscii(target_name);
    for (const auto& [k, v] : headers) {
        if (ToLowerAscii(k) == target_low) return v;
    }
    return std::nullopt;
}

[[nodiscard]] inline std::string SerializeLineJson(const core::Value& v) {
    std::string line;
    core::JsonLimits lim;
    lim.max_bytes = 8u * 1024u * 1024u;
    lim.max_nodes = 262144u;
    lim.max_string_bytes = 4u * 1024u * 1024u;
    if (core::SerializeCanonicalJson(v, line, nullptr, lim) != core::JsonError::NONE) {
        return {};
    }
    return line;
}

// Result frames can contain many more objects than a request. Keep request
// bounds independent of the size of a world observation or rehearsal.
[[nodiscard]] inline core::JsonLimits ResultLimits() {
    core::JsonLimits limits;
    limits.max_bytes=64u*1024u*1024u;
    limits.max_string_bytes=48u*1024u*1024u;
    limits.max_nodes=4u*1024u*1024u;
    limits.max_container_items=512u*1024u;
    limits.max_depth=128u;
    return limits;
}

[[nodiscard]] inline std::string EncodeResultJson(const core::Value& message) {
    std::string bytes;
    if (core::SerializeCanonicalJson(message,bytes,nullptr,ResultLimits())!=core::JsonError::NONE) return {};
    return bytes;
}

[[nodiscard]] inline core::Value MakeIntDecimalValue(std::int64_t val) {
    std::string norm;
    (void)core::NormalizeNumber(std::to_string(val), norm);
    return core::Value{core::Decimal{std::move(norm)}};
}

[[nodiscard]] inline core::Value MakeJsonRpcError(
    const core::Value& id,
    int code,
    std::string message,
    std::optional<core::Value> data = std::nullopt
) {
    core::Value::Object err_obj;
    err_obj.emplace_back("code", MakeIntDecimalValue(code));
    err_obj.emplace_back("message", core::Value{std::move(message)});
    if (data) err_obj.emplace_back("data", std::move(*data));
    core::Value::Object resp;
    resp.emplace_back("jsonrpc", core::Value{"2.0"});
    resp.emplace_back("id", id);
    resp.emplace_back("error", core::Value{std::move(err_obj)});
    return core::common_detail::MakeObject(std::move(resp));
}

[[nodiscard]] inline core::Value MakeJsonRpcResult(const core::Value& id, core::Value result) {
    core::Value::Object resp;
    resp.emplace_back("jsonrpc", core::Value{"2.0"});
    resp.emplace_back("id", id);
    resp.emplace_back("result", std::move(result));
    return core::common_detail::MakeObject(std::move(resp));
}

[[nodiscard]] inline std::vector<McpSseEvent> ParseSseStream(std::string_view body) {
    std::vector<McpSseEvent> events;
    McpSseEvent cur;
    std::istringstream iss{std::string(body)};
    std::string line;
    bool in_event = false;
    while (std::getline(iss, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.empty()) {
            if (in_event) {
                events.push_back(std::move(cur));
                cur = McpSseEvent{};
                in_event = false;
            }
            continue;
        }
        in_event = true;
        if (line.rfind("event:", 0) == 0) {
            std::string_view val(line.data() + 6, line.size() - 6);
            if (!val.empty() && val.front() == ' ') val.remove_prefix(1);
            cur.event = std::string(val);
        } else if (line.rfind("id:", 0) == 0) {
            std::string_view val(line.data() + 3, line.size() - 3);
            if (!val.empty() && val.front() == ' ') val.remove_prefix(1);
            cur.id = std::string(val);
        } else if (line.rfind("data:", 0) == 0) {
            std::string_view val(line.data() + 5, line.size() - 5);
            if (!val.empty() && val.front() == ' ') val.remove_prefix(1);
            if (!cur.data.empty()) cur.data.push_back('\n');
            cur.data.append(val);
        }
    }
    if (in_event) events.push_back(std::move(cur));
    return events;
}

} // namespace mcp_detail

// --- Protocol & Dispatch Bridge (M4.mcp) ---

// Optional session tools for a running application. The transport resolves the
// caller once per request; applications never receive the transport credential.
struct McpRequestTools {
    using Caller = std::optional<core::CommonPrincipalRef>;
    // A scoped session replaces the service handlers for this request only.
    std::function<bool(std::string_view,Caller&,McpRequestTools&)> channel;
    // A server can require a role-bound identity for all methods.
    std::function<std::string(const Caller&)> admission;
    struct Reply {
        core::Value structured_content;
        bool is_error{};
    };
    struct Resource {
        std::string uri;
        std::string name;
        std::string description;
        std::string revision;
    };
    std::function<std::vector<Resource>(const Caller&)> resources;
    // A handled URI with no descriptor is currently unavailable to this caller.
    std::function<bool(const Caller&,std::string_view,std::optional<Resource>&)> lookup;
    std::function<std::optional<core::Value>(const Caller&,std::string_view)> read;
    std::function<bool(const Caller&,std::string_view)> visible_world;
    std::function<bool(const Caller&,std::string_view)> author_events;
    std::function<bool(const Caller&,const core::Value&)> studio_events;
    std::function<std::string(const Caller&)> tool_revision;
    std::function<bool(std::string_view)> cancellable;
    using Cancellation=std::shared_ptr<std::atomic_bool>;
    std::function<void()> started;
    std::function<void(const core::Value&)> notify;
    std::function<void(const McpNotificationRecord&)> stream_progress;
    std::function<void(const Caller&, core::Value::Object&, std::string_view)> discover;
    std::function<std::optional<core::CommonToolResult>(const core::CommonPrincipalRef&,std::string_view,
        const core::Value&,std::string_view,Cancellation)> workbench;
    // A missing result delegates the call to the registered workbench.
    std::function<std::optional<Reply>(const Caller&,std::string_view,const core::Value&,std::string_view,Cancellation)> call;
};

class McpBridgeService {
public:
    using ProfilesProvider = std::function<std::vector<core::Value>()>;
    using ToolsProvider = std::function<std::vector<core::Value>()>;
    using ResolvePrincipalFn = std::function<bool(std::string_view, core::CommonPrincipalRef&)>;
    using InvokeToolFn = std::function<core::CommonToolResult(
        std::string_view, const core::Value&, const core::CommonPrincipalRef&, std::string_view)>;

    McpBridgeService();

    template <typename WorkbenchService>
    void BindWorkbench(WorkbenchService& workbench, std::string name="WorldLoom") {
        std::lock_guard<std::mutex> lock(mutex_);
        name_=std::move(name);
        profiles_fn_ = [&workbench]() {
            std::vector<core::Value> out;
            for (const auto& p : workbench.ListServiceProfiles()) {
                out.push_back(p.ToValue());
            }
            return out;
        };
        tools_fn_ = [&workbench]() {
            std::vector<core::Value> out;
            std::set<std::string> seen;
            for (const auto& prof : workbench.ListServiceProfiles()) {
                for (const auto& tb : prof.tools) {
                    if (!seen.insert(tb.name).second) continue;
                    core::Value::Object entry;
                    entry.emplace_back("name", core::Value{tb.name});
                    entry.emplace_back("serviceProfile",prof.reference.ToValue());
                    entry.emplace_back("inputSchemaRef", tb.input_schema.ToValue());
                    entry.emplace_back("outputSchemaRef", tb.output_schema.ToValue());
                    entry.emplace_back("completionScope", core::Value{tb.completion_scope});
                    entry.emplace_back("persistence", core::Value{tb.persistence});
                    out.push_back(core::common_detail::MakeObject(std::move(entry)));
                }
            }
            return out;
        };
        resolve_principal_fn_ = [&workbench](std::string_view token, core::CommonPrincipalRef& out_p) {
            return workbench.Authorization().ResolvePrincipal(token, out_p);
        };
        invoke_fn_ = [&workbench](
                         std::string_view tool_name,
                         const core::Value& arguments,
                         const core::CommonPrincipalRef& principal,
                         std::string_view now_ts) {
            return workbench.InvokeToolValue(tool_name, arguments, principal, now_ts);
        };
    }

    void BindSession(std::string name,ResolvePrincipalFn resolve) {
        std::lock_guard lock(mutex_);
        name_=std::move(name);
        resolve_principal_fn_=std::move(resolve);
        invoke_fn_={};
        tools_fn_={};
        profiles_fn_={};
    }

    void BindTools(std::function<McpRequestTools()> tools) {
        std::lock_guard lock(mutex_);
        tools_factory_=std::move(tools);
    }
    void BindKernelEventSource(const kernel::WorldRuntime* runtime);

    void RegisterKernelEventSource(std::string world_key, const kernel::WorldRuntime* runtime);
    void UnregisterKernelEventSource(std::string_view world_key);

    [[nodiscard]] static std::string CurrentUtcIso8601();
    void SetClockOverride(std::optional<std::string> fixed_iso8601);
    [[nodiscard]] std::string ResolveTimestamp(std::string_view explicit_ts) const;


    [[nodiscard]] bool IsVersionSupported(std::string_view ver) const;

    void NotifyStudio(core::Value notice);
    void NotifyOperation(const core::CommonOperationSnapshot& operation,
                         std::vector<McpNotificationRecord>* emitted=nullptr);
    [[nodiscard]] std::vector<McpNotificationRecord> DrainNotificationsSince(std::uint64_t after_cursor) const;

    [[nodiscard]] core::Value ProcessJsonRpcValue(
        const core::Value& req,
        std::optional<std::string_view> auth_token = std::nullopt,
        std::string_view transport_protocol_version = kMcpBaselineProtocolVersion,
        std::string_view now_timestamp = {},
        std::vector<McpNotificationRecord>* emitted_notifications = nullptr
    );

    [[nodiscard]] std::string ProcessJsonRpcText(
        std::string_view request_json,
        std::optional<std::string_view> auth_token = std::nullopt,
        std::string_view transport_protocol_version = kMcpBaselineProtocolVersion,
        std::string_view now_timestamp = {},
        std::ostream* diagnostic_err = nullptr,
        std::vector<McpNotificationRecord>* emitted_notifications = nullptr
    );

private:
    friend class McpStreamableHttpTransport;
    friend class McpStdioTransport;
    [[nodiscard]] core::Value Dispatch(
        const core::Value& req, std::optional<std::string_view> auth_token,
        std::string_view transport_protocol_version, std::string_view now_timestamp,
        std::vector<McpNotificationRecord>* emitted_notifications, const McpRequestTools& tools);
    [[nodiscard]] McpRequestTools::Caller ResolveCaller(
        const core::Value& params, std::optional<std::string_view> auth_token) const;

    [[nodiscard]] static std::optional<std::string> ExtractMetaProtocolVersion(const core::Value& params);

    [[nodiscard]] core::Value::Object DescribeServer(
        std::string_view effective_ver,
        bool resources
    ) const;

    [[nodiscard]] core::Value::Object DescribeTools(std::string_view effective_ver) const;

    [[nodiscard]] core::Value HandleToolsCall(
        const core::Value& id,
        const core::Value& params,
        const McpRequestTools::Caller& caller,
        std::string_view effective_ver,
        std::string_view now_timestamp,
        std::vector<McpNotificationRecord>* emitted_notifications,
        const McpRequestTools& tools
    );

    [[nodiscard]] core::Value HandleSubscriptionsListen(
        const core::Value& id,
        const core::Value& params,
        const McpRequestTools::Caller& caller, std::string_view effective_ver, const McpRequestTools& tools
    );

    [[nodiscard]] core::Value HandleResources(const core::Value& id,std::string_view method,
        const core::Value& params,const McpRequestTools::Caller& caller,const McpRequestTools& tools);
    void UpdateResources(const McpRequestTools::Caller& caller,const McpRequestTools& tools,bool catalog,const std::string& subscription);
    void TrackCatalog(const std::string& principal,std::string_view kind,std::string revision);
    void TrimNotificationsLocked();

    void SyncKernelNotificationsLocked();

    mutable std::mutex mutex_;
    const kernel::WorldRuntime* kernel_event_source_{nullptr};
    kernel::Revision last_kernel_event_rev_{0};
    struct NamedEventSource {
        const kernel::WorldRuntime* runtime{nullptr};
        kernel::Revision last_rev{0};
    };
    std::map<std::string, NamedEventSource> kernel_event_sources_{};
    std::optional<std::string> clock_override_{};
    ProfilesProvider profiles_fn_{};
    ToolsProvider tools_fn_{};
    ResolvePrincipalFn resolve_principal_fn_{};
    InvokeToolFn invoke_fn_{};
    std::uint64_t notification_seq_{0};
    std::uint64_t subscription_seq_{0};
    std::vector<McpNotificationRecord> notifications_;
    std::string name_{"WorldLoom"};
    std::function<McpRequestTools()> tools_factory_;
    using ScopedId=std::pair<std::string,std::string>;
    std::map<ScopedId,McpRequestTools::Cancellation> active_calls_;
    std::set<ScopedId> progress_tokens_;
    struct WatchKey {
        std::string principal,channel,uri;
        auto operator<=>(const WatchKey&) const = default;
    };
    struct WatchState {
        std::string revision;
        std::uint64_t generation{};
    };
    std::uint64_t watch_sequence_{};
    std::map<WatchKey,WatchState> watched_resources_;
    std::map<ScopedId,std::uint64_t> subscriptions_;
    std::map<ScopedId,std::string> catalog_revisions_;
};

// --- Stdio Transport & Client ---

class McpStdioTransport {
public:
    explicit McpStdioTransport(McpBridgeService& bridge) : bridge_(bridge) {}

    [[nodiscard]] std::string ProcessLine(
        std::string_view line,
        std::optional<std::string_view> auth_token = std::nullopt,
        std::ostream* err_out = nullptr,
        std::string_view now_timestamp = {}
    );

    std::size_t ServeStream(
        std::istream& in,
        std::ostream& out,
        std::ostream& err,
        std::optional<std::string_view> auth_token = std::nullopt,
        std::string_view now_timestamp = {}
    );

private:
    McpBridgeService& bridge_;
};

class McpStdioClient {
public:
    explicit McpStdioClient(McpStdioTransport& transport, std::string auth_token = {})
        : transport_(&transport), auth_token_(std::move(auth_token)) {}
    McpStdioClient(std::istream& incoming,std::ostream& outgoing)
        : incoming_(&incoming),outgoing_(&outgoing) {}

    using Observer=std::function<void(const core::Value&)>;
    void OnNotification(Observer receive) { receive_=std::move(receive); }
    [[nodiscard]] core::Value Request(std::string_view method,core::Value::Object params={},
        std::string_view protocol_version=kMcpBaselineProtocolVersion);
    [[nodiscard]] bool Notify(std::string_view method,core::Value::Object params={});
    [[nodiscard]] bool Cancel(const core::Value& request_id,std::string reason={});

    void SetAuthToken(std::string token) { auth_token_ = std::move(token); }

    [[nodiscard]] core::Value SendRawRpc(const core::Value& rpc_request);

    [[nodiscard]] core::Value Discover(std::string_view protocol_version = kMcpBaselineProtocolVersion);

    [[nodiscard]] core::Value ListTools();

    [[nodiscard]] core::Value CallTool(
        std::string_view tool_name,
        const core::Value& arguments,
        std::string_view protocol_version = kMcpBaselineProtocolVersion
    );

    [[nodiscard]] core::Value ListenSubscription(std::string sub_id = {}, std::string after_cursor = {});

    [[nodiscard]] const std::string& LastStdout() const noexcept { return last_stdout_; }
    [[nodiscard]] const std::string& LastStderr() const noexcept { return last_stderr_; }

private:
    McpStdioTransport* transport_{};
    std::istream* incoming_{};
    std::ostream* outgoing_{};
    std::mutex request_mutex_,write_mutex_;
    Observer receive_;
    std::string auth_token_;
    std::atomic<std::uint64_t> seq_{0};
    std::string last_stdout_{};
    std::string last_stderr_{};
};

// --- Streamable HTTP Transport, Real Loopback TCP Server & Client ---

class McpStreamableHttpTransport {
public:
    explicit McpStreamableHttpTransport(McpBridgeService& bridge, std::string endpoint="/mcp");

    void SetAllowedOrigins(std::set<std::string> origins);

    [[nodiscard]] McpHttpResponse HandleHttpRequest(const McpHttpRequest& req);
    [[nodiscard]] McpHttpResponse HandleHttpRequest(const McpHttpRequest& req, const McpRequestTools& tools);

private:
    mutable std::mutex mutex_;
    McpBridgeService& bridge_;
    std::string endpoint_;
    std::set<std::string> allowed_origins_;
};

class WorldHttpWsServer;
class McpLoopbackHttpServer {
public:
    explicit McpLoopbackHttpServer(McpStreamableHttpTransport& transport);
    ~McpLoopbackHttpServer();
    McpLoopbackHttpServer(const McpLoopbackHttpServer&)=delete;
    McpLoopbackHttpServer& operator=(const McpLoopbackHttpServer&)=delete;
    [[nodiscard]] bool Start(std::string_view host="127.0.0.1",std::uint16_t port=0);
    void Stop();
    [[nodiscard]] std::uint16_t Port() const noexcept;
private:
    std::unique_ptr<WorldHttpWsServer> server_;
};

class McpStreamableHttpClient {
public:
    explicit McpStreamableHttpClient(
        McpStreamableHttpTransport& transport,
        std::string auth_token = {},
        std::string origin = "http://localhost"
    );

    void SetAuthToken(std::string token) { auth_token_ = std::move(token); }
    void SetOrigin(std::string origin) { origin_ = std::move(origin); }
    [[nodiscard]] core::Value Request(std::string_view method,core::Value::Object params={},
        bool accept_sse=true,std::string_view protocol_version=kMcpBaselineProtocolVersion,
        std::vector<McpSseEvent>* out_sse_events=nullptr,std::optional<std::uint16_t> loopback_port=std::nullopt);
    [[nodiscard]] bool Notify(std::string_view method,core::Value::Object params={},
        std::optional<std::uint16_t> loopback_port=std::nullopt);

    [[nodiscard]] McpHttpResponse PostJson(
        const core::Value& rpc_req,
        bool accept_sse = true,
        std::string_view mcp_protocol_header = kMcpBaselineProtocolVersion,
        std::optional<std::uint16_t> loopback_port = std::nullopt
    ) const;

    [[nodiscard]] bool ExtractRpcFromResponse(
        const McpHttpResponse& http_resp,
        core::Value& out_rpc_resp,
        std::vector<McpSseEvent>* out_sse_events = nullptr
    ) const;

    [[nodiscard]] core::Value CallTool(
        std::string_view tool_name,
        const core::Value& arguments,
        bool accept_sse = true,
        std::string_view protocol_version = kMcpBaselineProtocolVersion,
        std::vector<McpSseEvent>* out_sse_events = nullptr,
        std::optional<std::uint16_t> loopback_port = std::nullopt
    );

    [[nodiscard]] core::Value ListenSubscription(
        std::string sub_id = {},
        std::string after_cursor = {},
        std::optional<std::uint16_t> loopback_port = std::nullopt
    );

private:
    [[nodiscard]] static McpHttpResponse SendOverLoopbackTcp(
        std::string_view host,
        std::uint16_t port,
        const McpHttpRequest& req
    );

    McpStreamableHttpTransport& transport_;
    std::string auth_token_;
    std::string origin_;
    std::atomic<std::uint64_t> seq_{0};
};

} // namespace worldloom::external
