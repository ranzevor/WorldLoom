#pragma once

#include <worldloom/core/common_schema.hpp>
#include <worldloom/core/json.hpp>

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace worldloom::external {

class McpStreamableHttpTransport;
struct McpHttpRequest;
struct McpHttpResponse;

struct WorldHttpApiResponse {
    int status_code{200};
    std::string content_type{"application/json; charset=utf-8"};
    std::string body{"{}"};
};

class WorldHttpWsServer {
public:
    struct Download {
        std::uint64_t size{};
        std::string filename,type;
        std::function<bool(std::uint64_t,std::string&)> read;
        std::function<void()> close;
    };
    using DownloadHandler=std::function<Download(std::string_view)>;
    void SetDownloadHandler(std::string path,DownloadHandler fn) {
        download_path_=std::move(path);
        download_=std::move(fn);
    }
    using ApiHandler = std::function<WorldHttpApiResponse(
        std::string_view method, std::string_view path, std::string_view query, std::string_view body)>;
    using ApiHandlerWithHeaders = std::function<WorldHttpApiResponse(
        std::string_view method, std::string_view path, std::string_view query, std::string_view body,
        const std::map<std::string, std::string>& headers)>;
    using McpHttpHandler = std::function<McpHttpResponse(const McpHttpRequest&)>;
    using WsOpenHandler = std::function<void(std::uint64_t conn_id, std::string_view query)>;
    using WsMessageHandler = std::function<void(std::uint64_t conn_id, std::string_view message)>;
    using WsBinaryHandler = std::function<void(std::uint64_t conn_id, std::span<const std::uint8_t> payload)>;
    using WsCloseHandler = std::function<void(std::uint64_t conn_id)>;

    using NativeSocket = std::uintptr_t;
    static inline constexpr NativeSocket kInvalidSocket = static_cast<NativeSocket>(~0ULL);

    WorldHttpWsServer() = default;
    ~WorldHttpWsServer();

    WorldHttpWsServer(const WorldHttpWsServer&) = delete;
    WorldHttpWsServer& operator=(const WorldHttpWsServer&) = delete;

    void SetWebRoot(std::filesystem::path web_root);
    void AddStaticMount(std::string prefix, std::filesystem::path web_root);
    using PublicAsset=std::function<bool(std::string_view,std::string&)>;
    void AddAssetSource(std::string prefix,PublicAsset handler);
    void SetMcpTransport(McpStreamableHttpTransport* mcp);
    void SetMcpHandler(McpHttpHandler handler);
    void SetApiHandler(ApiHandler fn);
    void SetApiHandlerWithHeaders(ApiHandlerWithHeaders fn);
    void SetMaxConnections(std::size_t max_conns) noexcept { max_connections_.store(max_conns > 0 ? max_conns : 1u); }
    // Applies to new connections. The 8 MiB default includes the frame currently being written.
    void SetWsSendQueueBytes(std::size_t bytes) noexcept { ws_send_queue_bytes_.store(bytes); }
    void SetWsHandlers(WsOpenHandler on_open, WsMessageHandler on_msg, WsCloseHandler on_close);
    void SetWsBinaryHandler(WsBinaryHandler on_bin);

    [[nodiscard]] bool Start(std::string_view bind_host, std::uint16_t port);
    void Stop();

    [[nodiscard]] std::uint16_t BoundPort() const noexcept { return bound_port_; }
    [[nodiscard]] bool IsRunning() const noexcept { return running_.load(); }

    [[nodiscard]] bool HasClientsInRoom(std::string_view room = {}) const;
    [[nodiscard]] std::vector<std::uint64_t> GetClientsInRoom(std::string_view room = {}) const;
    void SetClientRoom(std::uint64_t conn_id, std::string room);

    bool SendToClient(std::uint64_t conn_id, std::string_view text);
    bool SendBinaryToClient(std::uint64_t conn_id, std::span<const std::uint8_t> bytes);
    // Queues a complete frame in stream order. A full queue closes the subscription.
    bool QueueBinaryToClient(std::uint64_t conn_id, std::span<const std::uint8_t> bytes);
    void BroadcastRoom(std::string_view room, std::string_view text);
    void BroadcastBinaryRoom(std::string_view room, std::span<const std::uint8_t> bytes);

private:
    using WsFrame = std::shared_ptr<const std::vector<std::uint8_t>>;
    struct WsClient {
        NativeSocket sock{kInvalidSocket};
        std::string room{};
        std::mutex mutex;
        std::condition_variable ready;
        std::deque<WsFrame> frames;
        std::size_t byte_limit{}, queued_bytes{};
        std::uint64_t enqueued{}, sent{};
        bool closed{false};

        bool Send(WsFrame frame, bool wait_for_write);
        void WriteFrames();
        void Close();
        void CloseLocked();
    };

    struct WorkerSlot {
        std::thread thread;
        std::shared_ptr<std::atomic<bool>> finished;
    };

    void ReapFinishedWorkersLocked();
    void AcceptLoop();
    void HandleClient(NativeSocket sock, std::uint64_t conn_id);
    [[nodiscard]] std::shared_ptr<WsClient> FindClient(std::uint64_t conn_id) const;
    void BroadcastFrame(std::string_view room, WsFrame frame);
    static void SendHttpResponse(
        NativeSocket sock, int code, std::string_view ctype, std::string_view body);

    std::filesystem::path web_root_{};
    std::vector<std::pair<std::string, std::filesystem::path>> static_mounts_{};
    std::vector<std::pair<std::string,PublicAsset>> asset_sources_{};
    McpHttpHandler mcp_handler_{};
    std::string download_path_;
    DownloadHandler download_;
    ApiHandler api_handler_{};
    ApiHandlerWithHeaders api_handler_with_headers_{};
    WsOpenHandler ws_open_{};
    WsMessageHandler ws_msg_{};
    WsBinaryHandler ws_bin_{};
    WsCloseHandler ws_close_{};

    NativeSocket listen_sock_{kInvalidSocket};
    std::uint16_t bound_port_{0};
    std::atomic<bool> running_{false};
    std::atomic<std::uint64_t> next_conn_id_{0};
    std::atomic<std::size_t> max_connections_{256u};
    std::atomic<std::size_t> ws_send_queue_bytes_{8u * 1024u * 1024u};
    std::atomic<std::size_t> active_connections_{0u};
    std::thread accept_thread_;
    std::mutex worker_mutex_;
    std::vector<WorkerSlot> worker_threads_;
    mutable std::mutex ws_mutex_;
    std::map<std::uint64_t, std::shared_ptr<WsClient>> ws_clients_;
};

// Loopback HTTP + RFC 6455 WebSocket test client for real socket verification
class WorldHttpWsTestClient {
public:
    WorldHttpWsTestClient() = default;
    ~WorldHttpWsTestClient();

    [[nodiscard]] static WorldHttpApiResponse HttpRequest(
        std::string_view host, std::uint16_t port, std::string_view method,
        std::string_view path, std::string_view body = {},
        const std::map<std::string, std::string>& extra_headers = {});

    [[nodiscard]] bool ConnectWs(std::string_view host, std::uint16_t port, std::string_view path = "/ws");
    [[nodiscard]] bool SendWsText(std::string_view msg);
    [[nodiscard]] bool SendWsBinary(std::span<const std::uint8_t> bytes);
    [[nodiscard]] bool ReceiveWsAnyFrame(std::uint8_t& out_opcode, std::vector<std::uint8_t>& out_payload, int timeout_ms = 5000);
    [[nodiscard]] bool ReceiveWsBinary(std::vector<std::uint8_t>& out_bytes, int timeout_ms = 5000);
    [[nodiscard]] bool ReceiveWsText(std::string& out_msg, int timeout_ms = 5000);
    void CloseWs() noexcept;

private:
    WorldHttpWsServer::NativeSocket ws_sock_{WorldHttpWsServer::kInvalidSocket};
};

} // namespace worldloom::external
