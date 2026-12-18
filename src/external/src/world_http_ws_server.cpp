#include <worldloom/external/world_http_ws_server.hpp>
#include <worldloom/external/mcp_bridge_service.hpp>

#include <algorithm>
#include <array>
#include <cctype>
#include <chrono>
#include <charconv>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <sstream>
#include <utility>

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
#include <netinet/tcp.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

namespace worldloom::external {

namespace world_net_detail {

using NativeHandle = WorldHttpWsServer::NativeSocket;
inline constexpr NativeHandle kInvalidHandle = WorldHttpWsServer::kInvalidSocket;

#ifdef _WIN32
using OsSocket = SOCKET;

inline NativeHandle ToHandle(OsSocket s) noexcept {
    return static_cast<NativeHandle>(s);
}

inline OsSocket FromHandle(NativeHandle s) noexcept {
    return static_cast<OsSocket>(s);
}

inline void EnsureWinsock() noexcept {
    static const bool ok = []() {
        WSADATA wsa{};
        return WSAStartup(MAKEWORD(2, 2), &wsa) == 0;
    }();
    (void)ok;
}

inline void CloseSocket(NativeHandle s) noexcept {
    if (s != kInvalidHandle) closesocket(FromHandle(s));
}

inline void ShutdownSocket(NativeHandle s) noexcept {
    if (s != kInvalidHandle) ::shutdown(FromHandle(s), SD_BOTH);
}
#else
using OsSocket = int;

inline NativeHandle ToHandle(OsSocket s) noexcept {
    return s < 0 ? kInvalidHandle : static_cast<NativeHandle>(s);
}

inline OsSocket FromHandle(NativeHandle s) noexcept {
    return s == kInvalidHandle ? -1 : static_cast<int>(s);
}

inline void EnsureWinsock() noexcept {}

inline void CloseSocket(NativeHandle s) noexcept {
    if (s != kInvalidHandle) ::close(FromHandle(s));
}

inline void ShutdownSocket(NativeHandle s) noexcept {
    if (s != kInvalidHandle) ::shutdown(FromHandle(s), SHUT_RDWR);
}
#endif

[[nodiscard]] static bool WaitReadable(NativeHandle s, int timeout_ms) noexcept {
    if (s == kInvalidHandle) return false;
    const OsSocket os = FromHandle(s);
    fd_set rfds;
    FD_ZERO(&rfds);
    FD_SET(os, &rfds);
    timeval tv{};
    tv.tv_sec = timeout_ms / 1000;
    tv.tv_usec = (timeout_ms % 1000) * 1000;
#ifdef _WIN32
    return ::select(0, &rfds, nullptr, nullptr, &tv) > 0;
#else
    return ::select(os + 1, &rfds, nullptr, nullptr, &tv) > 0;
#endif
}

[[nodiscard]] static bool SendAll(NativeHandle s, std::span<const std::uint8_t> data) noexcept {
    if (s == kInvalidHandle) return false;
    const OsSocket os = FromHandle(s);
    std::size_t off = 0;
    while (off < data.size()) {
        const std::size_t rem = data.size() - off;
        const int chunk = rem > 65536u ? 65536 : static_cast<int>(rem);
#ifdef MSG_NOSIGNAL
        constexpr int send_flags = MSG_NOSIGNAL;
#else
        constexpr int send_flags = 0;
#endif
        const auto n = ::send(os, reinterpret_cast<const char*>(data.data() + off), chunk, send_flags);
        if (n <= 0) return false;
        off += static_cast<std::size_t>(n);
    }
    return true;
}

[[nodiscard]] static bool SendText(NativeHandle s, std::string_view text) noexcept {
    return SendAll(s, std::span<const std::uint8_t>(
        reinterpret_cast<const std::uint8_t*>(text.data()), text.size()));
}

struct RequestMessage {
    std::string method,target,body;
    std::map<std::string,std::string> headers;

    int Receive(NativeHandle socket,const std::atomic<bool>& running) {
        constexpr std::size_t max_header=64u*1024u;
        constexpr std::size_t max_body=8u*1024u*1024u;
        const auto end=std::chrono::steady_clock::now()+std::chrono::seconds(15);
        const auto handle=FromHandle(socket);
        std::string buffer;
        std::size_t pos=0;
        const auto receive=[&]() {
            while (running.load() && std::chrono::steady_clock::now()<end) {
                if (!WaitReadable(socket,200)) continue;
                char part[8192];
                const auto got=::recv(handle,part,sizeof(part),0);
                if (got<=0) return false;
                buffer.append(part,static_cast<std::size_t>(got));
                return true;
            }
            return false;
        };
        const auto read_line=[&](std::string& line,std::size_t limit) {
            if (pos>8192) {buffer.erase(0,pos);pos=0;}
            auto look=pos;
            for (;;) {
                const auto split=buffer.find("\r\n",look);
                if (split!=std::string::npos) {
                    if (split-pos>limit) return false;
                    line.assign(buffer,pos,split-pos);
                    pos=split+2;
                    return true;
                }
                if (buffer.size()-pos>limit+1) return false;
                if (buffer.size()>pos) look=buffer.size()-1;
                if (!receive()) return false;
            }
        };
        const auto copy=[&](std::size_t length) {
            while (length) {
                if (pos==buffer.size()) {
                    buffer.clear();
                    pos=0;
                    if (!receive()) return false;
                }
                const auto count=(std::min)(length,buffer.size()-pos);
                body.append(buffer,pos,count);
                pos+=count;
                length-=count;
            }
            return true;
        };
        const auto trim=[](std::string_view text) {
            const auto first=text.find_first_not_of(" \t");
            if (first==std::string_view::npos) return std::string_view{};
            return text.substr(first,text.find_last_not_of(" \t")-first+1);
        };
        std::string line,protocol,unexpected;
        if (!read_line(line,max_header)) return 400;
        std::istringstream start(line);
        if (!(start>>method>>target>>protocol) || start>>unexpected || target.empty() ||
            (protocol!="HTTP/1.0" && protocol!="HTTP/1.1")) return 400;
        auto remaining=max_header;
        for (;;) {
            if (!read_line(line,remaining) || line.size()+2>remaining) return 400;
            remaining-=line.size()+2;
            if (line.empty()) break;
            const auto colon=line.find(':');
            if (!colon || colon==std::string::npos) return 400;
            const auto key=mcp_detail::ToLowerAscii(std::string_view(line).substr(0,colon));
            if (key.find_first_of(" \r\n\t")!=std::string::npos) return 400;
            const auto value=trim(std::string_view(line).substr(colon+1));
            auto [entry,inserted]=headers.try_emplace(key,value);
            if (!inserted) {
                if (key!="accept" && key!="accept-encoding" && key!="connection" && key!="cache-control") return 400;
                entry->second.append(", ").append(value);
            }
        }
        const auto content=headers.find("content-length");
        const auto encoding=headers.find("transfer-encoding");
        if (encoding!=headers.end() &&
            (content!=headers.end() || mcp_detail::ToLowerAscii(encoding->second)!="chunked")) return 400;
        std::size_t length{};
        if (content!=headers.end()) {
            const auto& text=content->second;
            const auto parsed=std::from_chars(text.data(),text.data()+text.size(),length);
            if (parsed.ec!=std::errc{} || parsed.ptr!=text.data()+text.size()) return 400;
            if (length>max_body) return 413;
        }
        if (const auto expect=headers.find("expect");expect!=headers.end()) {
            if (mcp_detail::ToLowerAscii(expect->second)!="100-continue" ||
                !SendText(socket,"HTTP/1.1 100 Continue\r\n\r\n")) return 400;
        }
        if (encoding==headers.end()) return copy(length)?200:400;
        for (;;) {
            if (!read_line(line,8192)) return 400;
            const auto hex=trim(std::string_view(line).substr(0,line.find(';')));
            if (hex.empty()) return 400;
            const auto parsed=std::from_chars(hex.data(),hex.data()+hex.size(),length,16);
            if (parsed.ec!=std::errc{} || parsed.ptr!=hex.data()+hex.size()) return 400;
            if (!length) break;
            if (length>max_body-body.size()) return 413;
            if (!copy(length) || !read_line(line,0)) return 400;
        }
        for (;;) {
            if (!read_line(line,remaining) || line.size()+2>remaining) return 400;
            if (line.empty()) break;
            remaining-=line.size()+2;
            if (line.find(':')==std::string::npos) return 400;
        }
        return 200;
    }
};

[[nodiscard]] static bool RecvExact(NativeHandle s, std::uint8_t* dst, std::size_t len, int timeout_ms) noexcept {
    if (s == kInvalidHandle) return false;
    const OsSocket os = FromHandle(s);
    std::size_t got = 0;
    while (got < len) {
        if (timeout_ms >= 0 && !WaitReadable(s, timeout_ms)) return false;
        const std::size_t rem = len - got;
        const int chunk = rem > 65536u ? 65536 : static_cast<int>(rem);
        const auto n = ::recv(os, reinterpret_cast<char*>(dst + got), chunk, 0);
        if (n <= 0) return false;
        got += static_cast<std::size_t>(n);
    }
    return true;
}

[[nodiscard]] static std::array<std::uint8_t, 20> Sha1(std::string_view input) {
    auto rotl = [](std::uint32_t v, int bits) -> std::uint32_t {
        return (v << bits) | (v >> (32 - bits));
    };
    std::vector<std::uint8_t> msg(input.begin(), input.end());
    const std::uint64_t bit_len = static_cast<std::uint64_t>(msg.size()) * 8ULL;
    msg.push_back(0x80u);
    while ((msg.size() % 64u) != 56u) msg.push_back(0x00u);
    for (int i = 7; i >= 0; --i) {
        msg.push_back(static_cast<std::uint8_t>((bit_len >> (i * 8)) & 0xFFu));
    }
    std::uint32_t h0 = 0x67452301u, h1 = 0xEFCDAB89u, h2 = 0x98BADCFEu, h3 = 0x10325476u, h4 = 0xC3D2E1F0u;
    for (std::size_t off = 0; off < msg.size(); off += 64u) {
        std::uint32_t w[80]{};
        for (int i = 0; i < 16; ++i) {
            const std::size_t j = off + static_cast<std::size_t>(i) * 4u;
            w[i] = (static_cast<std::uint32_t>(msg[j]) << 24) |
                   (static_cast<std::uint32_t>(msg[j + 1]) << 16) |
                   (static_cast<std::uint32_t>(msg[j + 2]) << 8) |
                   static_cast<std::uint32_t>(msg[j + 3]);
        }
        for (int i = 16; i < 80; ++i) {
            w[i] = rotl(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
        }
        std::uint32_t a = h0, b = h1, c = h2, d = h3, e = h4;
        for (int i = 0; i < 80; ++i) {
            std::uint32_t f = 0, k = 0;
            if (i < 20) { f = (b & c) | ((~b) & d); k = 0x5A827999u; }
            else if (i < 40) { f = b ^ c ^ d; k = 0x6ED9EBA1u; }
            else if (i < 60) { f = (b & c) | (b & d) | (c & d); k = 0x8F1BBCDCu; }
            else { f = b ^ c ^ d; k = 0xCA62C1D6u; }
            const std::uint32_t tmp = rotl(a, 5) + f + e + k + w[i];
            e = d; d = c; c = rotl(b, 30); b = a; a = tmp;
        }
        h0 += a; h1 += b; h2 += c; h3 += d; h4 += e;
    }
    std::array<std::uint8_t, 20> out{};
    const std::uint32_t hs[5]{h0, h1, h2, h3, h4};
    for (int i = 0; i < 5; ++i) {
        out[static_cast<std::size_t>(i * 4)]     = static_cast<std::uint8_t>((hs[i] >> 24) & 0xFFu);
        out[static_cast<std::size_t>(i * 4 + 1)] = static_cast<std::uint8_t>((hs[i] >> 16) & 0xFFu);
        out[static_cast<std::size_t>(i * 4 + 2)] = static_cast<std::uint8_t>((hs[i] >> 8) & 0xFFu);
        out[static_cast<std::size_t>(i * 4 + 3)] = static_cast<std::uint8_t>(hs[i] & 0xFFu);
    }
    return out;
}

[[nodiscard]] static std::string Base64Encode(std::span<const std::uint8_t> bytes) {
    static constexpr char kTab[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    out.reserve(((bytes.size() + 2u) / 3u) * 4u);
    for (std::size_t i = 0; i < bytes.size(); i += 3u) {
        const std::uint32_t b0 = bytes[i];
        const std::uint32_t b1 = (i + 1u < bytes.size()) ? bytes[i + 1u] : 0u;
        const std::uint32_t b2 = (i + 2u < bytes.size()) ? bytes[i + 2u] : 0u;
        const std::uint32_t n = (b0 << 16) | (b1 << 8) | b2;
        out.push_back(kTab[(n >> 18) & 63u]);
        out.push_back(kTab[(n >> 12) & 63u]);
        out.push_back((i + 1u < bytes.size()) ? kTab[(n >> 6) & 63u] : '=');
        out.push_back((i + 2u < bytes.size()) ? kTab[n & 63u] : '=');
    }
    return out;
}

[[nodiscard]] static std::string WebSocketAcceptKey(std::string_view client_key) {
    const std::string combined = std::string(client_key) + "258EAFA5-E914-47DA-95CA-C5AB0DC85B11";
    const auto hash = Sha1(combined);
    return Base64Encode(hash);
}

[[nodiscard]] static std::vector<std::uint8_t> EncodeWsFrameBytes(
    std::uint8_t opcode, std::span<const std::uint8_t> payload, bool mask = false
) {
    std::vector<std::uint8_t> frame;
    frame.reserve(payload.size() + 14u);
    frame.push_back(static_cast<std::uint8_t>(0x80u | (opcode & 0x0Fu)));
    const std::uint8_t mbit = mask ? 0x80u : 0x00u;
    if (payload.size() < 126u) {
        frame.push_back(static_cast<std::uint8_t>(mbit | payload.size()));
    } else if (payload.size() <= 65535u) {
        frame.push_back(static_cast<std::uint8_t>(mbit | 126u));
        frame.push_back(static_cast<std::uint8_t>((payload.size() >> 8) & 0xFFu));
        frame.push_back(static_cast<std::uint8_t>(payload.size() & 0xFFu));
    } else {
        frame.push_back(static_cast<std::uint8_t>(mbit | 127u));
        const std::uint64_t len = payload.size();
        for (int i = 7; i >= 0; --i) frame.push_back(static_cast<std::uint8_t>((len >> (i * 8)) & 0xFFu));
    }
    if (mask) {
        const std::array<std::uint8_t, 4> key{0x37u, 0xFAu, 0x21u, 0x3Du};
        frame.insert(frame.end(), key.begin(), key.end());
        for (std::size_t i = 0; i < payload.size(); ++i) {
            frame.push_back(static_cast<std::uint8_t>(payload[i] ^ key[i & 3u]));
        }
    } else {
        frame.insert(frame.end(), payload.begin(), payload.end());
    }
    return frame;
}

[[nodiscard]] static std::vector<std::uint8_t> EncodeWsBinaryFrame(
    std::span<const std::uint8_t> payload, bool mask = false
) {
    return EncodeWsFrameBytes(0x2u, payload, mask);
}

[[nodiscard]] static std::vector<std::uint8_t> EncodeWsFrame(
    std::uint8_t opcode, std::string_view payload, bool mask = false
) {
    return EncodeWsFrameBytes(opcode, std::span<const std::uint8_t>(
        reinterpret_cast<const std::uint8_t*>(payload.data()), payload.size()), mask);
}

[[nodiscard]] static bool ReadWsFrameBytes(
    NativeHandle s, std::uint8_t& out_opcode, std::vector<std::uint8_t>& out_payload, int timeout_ms
) {
    std::uint8_t hdr[2]{};
    if (!RecvExact(s, hdr, 2u, timeout_ms)) return false;
    out_opcode = static_cast<std::uint8_t>(hdr[0] & 0x0Fu);
    const bool masked = (hdr[1] & 0x80u) != 0u;
    std::uint64_t len = static_cast<std::uint64_t>(hdr[1] & 0x7Fu);
    if (len == 126u) {
        std::uint8_t ext[2]{};
        if (!RecvExact(s, ext, 2u, timeout_ms)) return false;
        len = (static_cast<std::uint64_t>(ext[0]) << 8) | ext[1];
    } else if (len == 127u) {
        std::uint8_t ext[8]{};
        if (!RecvExact(s, ext, 8u, timeout_ms)) return false;
        len = 0;
        for (int i = 0; i < 8; ++i) len = (len << 8) | ext[i];
    }
    if (len > 4u * 1024u * 1024u) return false;
    std::array<std::uint8_t, 4> mask_key{};
    if (masked && !RecvExact(s, mask_key.data(), 4u, timeout_ms)) return false;
    out_payload.resize(static_cast<std::size_t>(len));
    if (len > 0u) {
        if (!RecvExact(s, out_payload.data(), static_cast<std::size_t>(len), timeout_ms)) {
            return false;
        }
        if (masked) {
            for (std::size_t i = 0; i < out_payload.size(); ++i) {
                out_payload[i] = static_cast<std::uint8_t>(out_payload[i] ^ mask_key[i & 3u]);
            }
        }
    }
    return true;
}

[[nodiscard]] static bool ReadWsFrame(
    NativeHandle s, std::uint8_t& out_opcode, std::string& out_payload, int timeout_ms
) {
    std::vector<std::uint8_t> bytes;
    if (!ReadWsFrameBytes(s, out_opcode, bytes, timeout_ms)) return false;
    out_payload.assign(reinterpret_cast<const char*>(bytes.data()), bytes.size());
    return true;
}

[[nodiscard]] static std::string MimeTypeForPath(const std::filesystem::path& p) {
    const auto ext = mcp_detail::ToLowerAscii(p.extension().string());
    if (ext == ".wasm") return "application/wasm";
    if (ext == ".html" || ext == ".htm") return "text/html; charset=utf-8";
    if (ext == ".js" || ext == ".mjs") return "application/javascript; charset=utf-8";
    if (ext == ".css") return "text/css; charset=utf-8";
    if (ext == ".svg") return "image/svg+xml";
    if (ext == ".json") return "application/json; charset=utf-8";
    if (ext == ".png") return "image/png";
    return "application/octet-stream";
}

} // namespace world_net_detail

WorldHttpWsServer::~WorldHttpWsServer() {
    Stop();
}

void WorldHttpWsServer::SetWebRoot(std::filesystem::path web_root) {
    web_root_ = std::move(web_root);
}

void WorldHttpWsServer::AddAssetSource(std::string prefix,PublicAsset handler) {
    if (!prefix.empty() && prefix.back()=='/' && handler)
        asset_sources_.emplace_back(std::move(prefix),std::move(handler));
}

void WorldHttpWsServer::AddStaticMount(std::string prefix, std::filesystem::path web_root) {
    if (prefix.empty() || prefix.front() != '/') prefix.insert(prefix.begin(), '/');
    while (prefix.size() > 1u && prefix.back() == '/') prefix.pop_back();
    static_mounts_.emplace_back(std::move(prefix), std::move(web_root));
}

void WorldHttpWsServer::SetMcpTransport(McpStreamableHttpTransport* transport) {
    if (!transport) SetMcpHandler({});
    else SetMcpHandler([transport](const McpHttpRequest& request){return transport->HandleHttpRequest(request);});
}

void WorldHttpWsServer::SetMcpHandler(McpHttpHandler handler) {
    mcp_handler_ = std::move(handler);
}

void WorldHttpWsServer::SetApiHandler(ApiHandler fn) {
    api_handler_ = std::move(fn);
}

void WorldHttpWsServer::SetApiHandlerWithHeaders(ApiHandlerWithHeaders fn) {
    api_handler_with_headers_ = std::move(fn);
}

void WorldHttpWsServer::SetWsHandlers(WsOpenHandler on_open, WsMessageHandler on_msg, WsCloseHandler on_close) {
    ws_open_ = std::move(on_open);
    ws_msg_ = std::move(on_msg);
    ws_close_ = std::move(on_close);
}

void WorldHttpWsServer::SetWsBinaryHandler(WsBinaryHandler on_bin) {
    ws_bin_ = std::move(on_bin);
}

bool WorldHttpWsServer::Start(std::string_view bind_host, std::uint16_t port) {
    Stop();
    world_net_detail::EnsureWinsock();
    const auto raw_sock = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    listen_sock_ = world_net_detail::ToHandle(raw_sock);
    if (listen_sock_ == kInvalidSocket) return false;
    const auto os_sock = world_net_detail::FromHandle(listen_sock_);
#ifndef _WIN32
    int yes = 1;
    (void)::setsockopt(os_sock, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));
#endif
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    const std::string host_s(bind_host);
    if (::inet_pton(AF_INET, host_s.c_str(), &addr.sin_addr) != 1) {
        Stop();
        return false;
    }
    if (::bind(os_sock, reinterpret_cast<const sockaddr*>(&addr), sizeof(addr)) != 0) {
        Stop();
        return false;
    }
    socklen_t len = sizeof(addr);
    if (::getsockname(os_sock, reinterpret_cast<sockaddr*>(&addr), &len) != 0) {
        Stop();
        return false;
    }
    bound_port_ = ntohs(addr.sin_port);
    if (::listen(os_sock, 64) != 0) {
        Stop();
        return false;
    }
    running_.store(true);
    accept_thread_ = std::thread([this]() { AcceptLoop(); });
    return true;
}

void WorldHttpWsServer::Stop() {
    const bool was = running_.exchange(false);
    (void)was;
    {
        std::lock_guard<std::mutex> lock(ws_mutex_);
        for (auto& [id, client] : ws_clients_) {
            (void)id;
            client->Close();
        }
    }
    if (accept_thread_.joinable()) accept_thread_.join();
    if (listen_sock_ != kInvalidSocket) {
        world_net_detail::CloseSocket(std::exchange(listen_sock_, kInvalidSocket));
    }
    std::vector<WorkerSlot> workers;
    {
        std::lock_guard<std::mutex> lock(worker_mutex_);
        workers = std::move(worker_threads_);
    }
    for (auto& w : workers) {
        if (w.thread.joinable()) w.thread.join();
    }
    bound_port_ = 0;
}

void WorldHttpWsServer::ReapFinishedWorkersLocked() {
    auto it = worker_threads_.begin();
    while (it != worker_threads_.end()) {
        if (it->finished && it->finished->load(std::memory_order_acquire)) {
            if (it->thread.joinable()) it->thread.join();
            it = worker_threads_.erase(it);
        } else {
            ++it;
        }
    }
}

bool WorldHttpWsServer::HasClientsInRoom(std::string_view room) const {
    std::lock_guard<std::mutex> lock(ws_mutex_);
    if (room.empty()) return !ws_clients_.empty();
    for (const auto& [id, cli] : ws_clients_) {
        (void)id;
        if (cli->room == room) return true;
    }
    return false;
}

std::vector<std::uint64_t> WorldHttpWsServer::GetClientsInRoom(std::string_view room) const {
    std::vector<std::uint64_t> ids;
    std::lock_guard<std::mutex> lock(ws_mutex_);
    for (const auto& [id, cli] : ws_clients_) {
        if (room.empty() || cli->room == room) ids.push_back(id);
    }
    return ids;
}

void WorldHttpWsServer::SetClientRoom(std::uint64_t conn_id, std::string room) {
    std::lock_guard<std::mutex> lock(ws_mutex_);
    if (auto it = ws_clients_.find(conn_id); it != ws_clients_.end()) {
        it->second->room = std::move(room);
    }
}

void WorldHttpWsServer::WsClient::CloseLocked() {
    if (closed) return;
    closed = true;
    frames.clear();
    queued_bytes = 0;
    world_net_detail::ShutdownSocket(sock);
    ready.notify_all();
}

void WorldHttpWsServer::WsClient::Close() {
    std::lock_guard lock(mutex);
    CloseLocked();
}

bool WorldHttpWsServer::WsClient::Send(WsFrame frame, bool wait_for_write) {
    std::unique_lock lock(mutex);
    if (closed) return false;
    if (frame->size() > byte_limit - queued_bytes) {
        CloseLocked();
        return false;
    }
    frames.push_back(std::move(frame));
    queued_bytes += frames.back()->size();
    const auto ticket = ++enqueued;
    ready.notify_all();
    if (!wait_for_write) return true;
    ready.wait(lock, [&] { return closed || sent >= ticket; });
    return sent >= ticket;
}

void WorldHttpWsServer::WsClient::WriteFrames() {
    std::unique_lock lock(mutex);
    for (;;) {
        ready.wait(lock, [&] { return closed || !frames.empty(); });
        if (closed) return;
        auto frame = std::move(frames.front());
        frames.pop_front();
        lock.unlock();
        const bool written = world_net_detail::SendAll(sock, *frame);
        lock.lock();
        if (!written) CloseLocked();
        if (closed) return;
        queued_bytes -= frame->size();
        ++sent;
        ready.notify_all();
    }
}

std::shared_ptr<WorldHttpWsServer::WsClient> WorldHttpWsServer::FindClient(std::uint64_t conn_id) const {
    std::lock_guard lock(ws_mutex_);
    const auto it = ws_clients_.find(conn_id);
    return it == ws_clients_.end() ? nullptr : it->second;
}

bool WorldHttpWsServer::SendToClient(std::uint64_t conn_id, std::string_view text) {
    const auto client = FindClient(conn_id);
    return client && client->Send(std::make_shared<const std::vector<std::uint8_t>>(
        world_net_detail::EncodeWsFrame(0x1u, text)), true);
}

bool WorldHttpWsServer::SendBinaryToClient(std::uint64_t conn_id, std::span<const std::uint8_t> bytes) {
    const auto client = FindClient(conn_id);
    return client && client->Send(std::make_shared<const std::vector<std::uint8_t>>(
        world_net_detail::EncodeWsBinaryFrame(bytes)), true);
}

bool WorldHttpWsServer::QueueBinaryToClient(std::uint64_t conn_id, std::span<const std::uint8_t> bytes) {
    const auto client = FindClient(conn_id);
    return client && client->Send(std::make_shared<const std::vector<std::uint8_t>>(
        world_net_detail::EncodeWsBinaryFrame(bytes)), false);
}

void WorldHttpWsServer::BroadcastFrame(std::string_view room, WsFrame frame) {
    std::vector<std::shared_ptr<WsClient>> targets;
    {
        std::lock_guard<std::mutex> lock(ws_mutex_);
        for (const auto& [id, cli] : ws_clients_) {
            (void)id;
            if (room.empty() || cli->room == room) targets.push_back(cli);
        }
    }
    for (const auto& target : targets) (void)target->Send(frame, false);
}

void WorldHttpWsServer::BroadcastRoom(std::string_view room, std::string_view text) {
    BroadcastFrame(room, std::make_shared<const std::vector<std::uint8_t>>(world_net_detail::EncodeWsFrame(0x1u, text)));
}

void WorldHttpWsServer::BroadcastBinaryRoom(std::string_view room, std::span<const std::uint8_t> bytes) {
    BroadcastFrame(room, std::make_shared<const std::vector<std::uint8_t>>(world_net_detail::EncodeWsBinaryFrame(bytes)));
}

void WorldHttpWsServer::AcceptLoop() {
    const auto os_listen = world_net_detail::FromHandle(listen_sock_);
    while (running_.load()) {
        if (!world_net_detail::WaitReadable(listen_sock_, 50)) {
            std::lock_guard<std::mutex> lock(worker_mutex_);
            ReapFinishedWorkersLocked();
            continue;
        }
        const auto cli_os = ::accept(os_listen, nullptr, nullptr);
        const auto cli = world_net_detail::ToHandle(cli_os);
        if (cli == kInvalidSocket) {
            if (!running_.load()) break;
            continue;
        }
        if (active_connections_.load(std::memory_order_acquire) >= max_connections_.load(std::memory_order_acquire)) {
            SendHttpResponse(cli, 503, "application/json; charset=utf-8",
                             "{\"ok\":false,\"error\":\"max_connections_exceeded\"}");
            world_net_detail::CloseSocket(cli);
            continue;
        }
        const std::uint64_t cid = ++next_conn_id_;
        active_connections_.fetch_add(1u, std::memory_order_acq_rel);
        auto done = std::make_shared<std::atomic<bool>>(false);
        std::lock_guard<std::mutex> lock(worker_mutex_);
        ReapFinishedWorkersLocked();
        worker_threads_.push_back(WorkerSlot{
            std::thread([this, cli, cid, done]() {
                HandleClient(cli, cid);
                active_connections_.fetch_sub(1u, std::memory_order_acq_rel);
                done->store(true, std::memory_order_release);
            }),
            done,
        });
    }
}

void WorldHttpWsServer::HandleClient(NativeSocket sock, std::uint64_t conn_id) {
    const auto os_sock = world_net_detail::FromHandle(sock);
    {
        const int nodelay = 1;
#ifdef _WIN32
        const DWORD timeout_ms = 15000;
        ::setsockopt(os_sock, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&nodelay), sizeof(nodelay));
        ::setsockopt(os_sock, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&timeout_ms), sizeof(timeout_ms));
        ::setsockopt(os_sock, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&timeout_ms), sizeof(timeout_ms));
#else
        timeval tv{};
        tv.tv_sec = 15;
        tv.tv_usec = 0;
        ::setsockopt(os_sock, IPPROTO_TCP, TCP_NODELAY, &nodelay, sizeof(nodelay));
        ::setsockopt(os_sock, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
        ::setsockopt(os_sock, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
#endif
    }
    world_net_detail::RequestMessage request;
    const int status=request.Receive(sock,running_);
    if (status!=200) {
        if (running_.load()) SendHttpResponse(sock,status,"application/json",
            status==413 ? R"({"error":"Request body too large"})" : R"({"error":"Incomplete or invalid HTTP request"})");
        world_net_detail::CloseSocket(sock);
        return;
    }
    const auto& method=request.method;
    const auto& full_target=request.target;
    const auto& headers=request.headers;
    const auto& body=request.body;
    std::string path = full_target;
    std::string query;
    if (const auto qpos = full_target.find('?'); qpos != std::string::npos) {
        path = full_target.substr(0, qpos);
        query = full_target.substr(qpos + 1u);
    }

    // 1. WebSocket Upgrade on /ws
    const auto upg = headers.find("upgrade");
    const auto ws_key = headers.find("sec-websocket-key");
    if ((ws_open_ || ws_msg_ || ws_bin_) && path == "/ws" && upg != headers.end() &&
        mcp_detail::ToLowerAscii(upg->second) == "websocket" && ws_key != headers.end()) {
        const std::string accept = world_net_detail::WebSocketAcceptKey(ws_key->second);
        std::ostringstream resp;
        resp << "HTTP/1.1 101 Switching Protocols\r\n"
             << "Upgrade: websocket\r\n"
             << "Connection: Upgrade\r\n"
             << "Sec-WebSocket-Accept: " << accept << "\r\n\r\n";
        if (!world_net_detail::SendText(sock, resp.str())) {
            world_net_detail::CloseSocket(sock);
            return;
        }
        auto client = std::make_shared<WsClient>();
        client->sock = sock;
        client->byte_limit = ws_send_queue_bytes_.load();
        std::jthread writer;
        try {
            writer = std::jthread([client](std::stop_token stop) {
                std::stop_callback close_on_stop(stop, [&] { client->Close(); });
                client->WriteFrames();
            });
        } catch (const std::system_error&) {
            world_net_detail::CloseSocket(sock);
            return;
        }
        {
            std::lock_guard<std::mutex> lock(ws_mutex_);
            ws_clients_[conn_id] = client;
        }
        const auto send_control = [&](std::uint8_t opcode, std::string_view data) {
            return client->Send(std::make_shared<const std::vector<std::uint8_t>>(
                world_net_detail::EncodeWsFrame(opcode, data)), true);
        };
        if (ws_open_) ws_open_(conn_id, query);
        auto last_rx = std::chrono::steady_clock::now();
        auto last_ping = last_rx;
        while (running_.load()) {
            std::uint8_t opcode = 0;
            std::string payload;
            if (!world_net_detail::WaitReadable(sock, 200)) {
                const auto now = std::chrono::steady_clock::now();
                if (now - last_rx > std::chrono::seconds(45)) break;
                if (now - last_ping > std::chrono::seconds(15)) {
                    if (!send_control(0x9u, "wl")) break;
                    last_ping = now;
                }
                continue;
            }
            if (!world_net_detail::ReadWsFrame(sock, opcode, payload, 2000)) break;
            last_rx = std::chrono::steady_clock::now();
            if (opcode == 0x8u) {
                (void)send_control(0x8u, payload);
                break;
            }
            if (opcode == 0x9u) {
                if (!send_control(0xAu, payload)) break;
                continue;
            }
            if (opcode == 0xAu) continue;
            if (opcode == 0x1u && ws_msg_) {
                ws_msg_(conn_id, payload);
            } else if (opcode == 0x2u && ws_bin_) {
                ws_bin_(conn_id, std::span<const std::uint8_t>(
                    reinterpret_cast<const std::uint8_t*>(payload.data()), payload.size()));
            }
        }
        {
            std::lock_guard<std::mutex> lock(ws_mutex_);
            ws_clients_.erase(conn_id);
        }
        client->Close();
        writer.join();
        world_net_detail::CloseSocket(sock);
        if (ws_close_) ws_close_(conn_id);
        return;
    }

    // 2. Each registered MCP server owns its complete route.
    if ((path == "/mcp" || path.starts_with("/mcp/")) && mcp_handler_) {
        McpHttpRequest mreq;
        mreq.method = method;
        mreq.path = path;
        mreq.headers = std::move(request.headers);
        mreq.body = std::move(request.body);
        mcp_detail::StreamReply stream([sock](std::string_view text) {
            return world_net_detail::SendText(sock,text);
        });
        mreq.stream_event=[&stream](std::string_view data){return stream.Event(data);};
        (void)stream.Finish(mcp_handler_(mreq));
        world_net_detail::CloseSocket(sock);
        return;
    }

    if (download_ && path==download_path_ && method=="POST") {
        Download file;
        bool sent=false;
        try {
            file=download_(body);
            if (file.read && file.size && !file.type.empty() && file.type.find_first_of("\r\n")==std::string::npos) {
                constexpr char hex[]="0123456789ABCDEF";
                std::string name;
                for (const unsigned char c:file.filename) {
                    name+='%';name+=hex[c>>4];name+=hex[c&15];
                }
                const std::string head="HTTP/1.1 200 OK\r\nContent-Type: "+file.type+
                    "\r\nContent-Disposition: attachment; filename*=UTF-8''"+name+
                    "\r\nContent-Length: "+std::to_string(file.size)+
                    "\r\nCache-Control: no-store\r\nConnection: close\r\n\r\n";
                std::string chunk;
                for (std::uint64_t at=0;at<file.size && running_.load();) {
                    chunk.clear();
                    if (!file.read(at,chunk) || chunk.empty() || chunk.size()>file.size-at) break;
                    if (!sent) {
                        sent=true;
                        if (!world_net_detail::SendText(sock,head)) break;
                    }
                    if (!world_net_detail::SendText(sock,chunk)) break;
                    at+=chunk.size();
                }
            }
        } catch (...) {}
        if (file.close) try {file.close();} catch (...) {}
        if (!sent) SendHttpResponse(sock,409,"text/plain; charset=utf-8","Download no longer available");
        world_net_detail::CloseSocket(sock);
        return;
    }
    // 3. REST API (/api/*)
    if (path.rfind("/api/", 0) == 0 && (api_handler_with_headers_ || api_handler_)) {
        const auto resp = api_handler_with_headers_
            ? api_handler_with_headers_(method, path, query, body, headers)
            : api_handler_(method, path, query, body);
        SendHttpResponse(sock, resp.status_code, resp.content_type, resp.body);
        world_net_detail::CloseSocket(sock);
        return;
    }

    auto serve_static = [&](const std::filesystem::path& root_dir, std::string rel) -> bool {
        if (rel.empty() || rel == "/") rel = "index.html";
        if (rel.front() == '/') rel.erase(rel.begin());
        if (rel.find("..") != std::string::npos || rel.find('\\') != std::string::npos) {
            SendHttpResponse(sock, 403, "text/plain; charset=utf-8", "Forbidden");
            return true;
        }
        std::error_code ec;
        const auto root_canon = std::filesystem::weakly_canonical(root_dir, ec);
        const auto target = std::filesystem::weakly_canonical(root_dir / rel, ec);
        bool within_root = !ec && (target == root_canon);
        if (!ec && !within_root) {
            const auto rel_check = target.lexically_relative(root_canon);
            within_root = !rel_check.empty() && !rel_check.is_absolute();
            if (within_root) {
                for (const auto& part : rel_check) {
                    if (part == "..") {
                        within_root = false;
                        break;
                    }
                }
            }
        }
        if (ec || !within_root || !std::filesystem::is_regular_file(target, ec)) {
            return false;
        }
        std::ifstream in(target, std::ios::binary);
        if (!in.is_open()) {
            SendHttpResponse(sock, 500, "text/plain; charset=utf-8", "Read Failed");
            return true;
        }
        std::string file_bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        SendHttpResponse(sock, 200, world_net_detail::MimeTypeForPath(target), file_bytes);
        return true;
    };

    // 4a. Prefix-mounted static web roots (e.g. /play -> generic manifest-driven Web client)
    if (method == "GET") {
        for (const auto& [prefix,source]:asset_sources_) if (path.starts_with(prefix)) {
            std::string bytes;
            const auto name=std::string_view(path).substr(prefix.size());
            if (source(name,bytes)) SendHttpResponse(sock,200,world_net_detail::MimeTypeForPath(std::filesystem::path(name)),bytes);
            else SendHttpResponse(sock,404,"text/plain; charset=utf-8","Not Found");
            world_net_detail::CloseSocket(sock);
            return;
        }
        for (const auto& [prefix, mount_root] : static_mounts_) {
            if (mount_root.empty()) continue;
            if (path == prefix) {
                std::ostringstream redir;
                redir << "HTTP/1.1 302 Found\r\nLocation: " << prefix << "/\r\nContent-Length: 0\r\nConnection: close\r\n\r\n";
                (void)world_net_detail::SendText(sock, redir.str());
                world_net_detail::CloseSocket(sock);
                return;
            }
            if (path.size() > prefix.size() && path.compare(0, prefix.size(), prefix) == 0 && path[prefix.size()] == '/') {
                const std::string sub_rel = path.substr(prefix.size() + 1u);
                if (serve_static(mount_root, sub_rel)) {
                    world_net_detail::CloseSocket(sock);
                    return;
                }
                SendHttpResponse(sock, 404, "text/plain; charset=utf-8", "Not Found");
                world_net_detail::CloseSocket(sock);
                return;
            }
        }
    }

    // 4b. Default static web files from web_root_
    if (!web_root_.empty() && method == "GET") {
        std::string rel = (path == "/") ? "index.html" : path.substr(1u);
        if (serve_static(web_root_, std::move(rel))) {
            world_net_detail::CloseSocket(sock);
            return;
        }
        SendHttpResponse(sock, 404, "text/plain; charset=utf-8", "Not Found");
        world_net_detail::CloseSocket(sock);
        return;
    }

    SendHttpResponse(sock, 404, "text/plain; charset=utf-8", "Not Found");
    world_net_detail::CloseSocket(sock);
}

void WorldHttpWsServer::SendHttpResponse(
    NativeSocket sock, int code, std::string_view ctype, std::string_view body
) {
    const char* status = "Error";
    switch (code) {
        case 200: status = "OK"; break;
        case 201: status = "Created"; break;
        case 400: status = "Bad Request"; break;
        case 401: status = "Unauthorized"; break;
        case 403: status = "Forbidden"; break;
        case 404: status = "Not Found"; break;
        case 409: status = "Conflict"; break;
        case 500: status = "Internal Server Error"; break;
        case 503: status = "Service Unavailable"; break;
        default: break;
    }
    std::ostringstream wire;
    wire << "HTTP/1.1 " << code << " " << status << "\r\n"
         << "Content-Type: " << ctype << "\r\n"
         << "Cache-Control: no-store\r\n"
         << "Content-Length: " << body.size() << "\r\n"
         << "Connection: close\r\n\r\n";
    (void)world_net_detail::SendText(sock, wire.str());
    (void)world_net_detail::SendText(sock, body);
}

WorldHttpWsTestClient::~WorldHttpWsTestClient() {
    CloseWs();
}

WorldHttpApiResponse WorldHttpWsTestClient::HttpRequest(
    std::string_view host, std::uint16_t port, std::string_view method,
    std::string_view path, std::string_view body,
    const std::map<std::string, std::string>& extra_headers
) {
    WorldHttpApiResponse fail{503, "text/plain", ""};
    world_net_detail::EnsureWinsock();
    const auto os_fd = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    const auto fd = world_net_detail::ToHandle(os_fd);
    if (fd == world_net_detail::kInvalidHandle) return fail;
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    if (::inet_pton(AF_INET, std::string(host).c_str(), &addr.sin_addr) != 1 ||
        ::connect(os_fd, reinterpret_cast<const sockaddr*>(&addr), sizeof(addr)) != 0) {
        world_net_detail::CloseSocket(fd);
        return fail;
    }
    std::ostringstream req;
    req << method << " " << path << " HTTP/1.1\r\n"
        << "Host: " << host << ":" << port << "\r\n"
        << "Content-Type: application/json\r\n";
    for (const auto& [hk, hv] : extra_headers) {
        req << hk << ": " << hv << "\r\n";
    }
    req << "Content-Length: " << body.size() << "\r\n"
        << "Connection: close\r\n\r\n" << body;
    (void)world_net_detail::SendText(fd, req.str());
    std::string raw;
    char buf[4096];
    while (true) {
        const int n = ::recv(os_fd, buf, sizeof(buf), 0);
        if (n <= 0) break;
        raw.append(buf, static_cast<std::size_t>(n));
    }
    world_net_detail::CloseSocket(fd);
    const auto sep = raw.find("\r\n\r\n");
    if (sep == std::string::npos) return fail;
    WorldHttpApiResponse out;
    std::istringstream hs(raw.substr(0, sep));
    std::string sl, proto;
    if (std::getline(hs, sl)) {
        std::istringstream sls(sl);
        sls >> proto >> out.status_code;
    }
    out.body = raw.substr(sep + 4u);
    return out;
}

bool WorldHttpWsTestClient::ConnectWs(std::string_view host, std::uint16_t port, std::string_view path) {
    CloseWs();
    world_net_detail::EnsureWinsock();
    const auto os_fd = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    ws_sock_ = world_net_detail::ToHandle(os_fd);
    if (ws_sock_ == world_net_detail::kInvalidHandle) return false;
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    if (::inet_pton(AF_INET, std::string(host).c_str(), &addr.sin_addr) != 1 ||
        ::connect(os_fd, reinterpret_cast<const sockaddr*>(&addr), sizeof(addr)) != 0) {
        CloseWs();
        return false;
    }
    const std::string key = "dGhlIHNhbXBsZSBub25jZQ==";
    std::ostringstream req;
    req << "GET " << path << " HTTP/1.1\r\n"
        << "Host: " << host << ":" << port << "\r\n"
        << "Upgrade: websocket\r\n"
        << "Connection: Upgrade\r\n"
        << "Sec-WebSocket-Key: " << key << "\r\n"
        << "Sec-WebSocket-Version: 13\r\n\r\n";
    if (!world_net_detail::SendText(ws_sock_, req.str())) {
        CloseWs();
        return false;
    }
    std::string hdrs;
    char ch = 0;
    while (hdrs.find("\r\n\r\n") == std::string::npos) {
        if (!world_net_detail::WaitReadable(ws_sock_, 3000) || ::recv(os_fd, &ch, 1, 0) <= 0) {
            CloseWs();
            return false;
        }
        hdrs.push_back(ch);
        if (hdrs.size() > 8192u) { CloseWs(); return false; }
    }
    const std::string expected_accept = world_net_detail::WebSocketAcceptKey(key);
    if (hdrs.find("101") == std::string::npos || hdrs.find(expected_accept) == std::string::npos) {
        CloseWs();
        return false;
    }
    return true;
}

bool WorldHttpWsTestClient::SendWsText(std::string_view msg) {
    if (ws_sock_ == world_net_detail::kInvalidHandle) return false;
    return world_net_detail::SendAll(ws_sock_, world_net_detail::EncodeWsFrame(0x1u, msg, true));
}

bool WorldHttpWsTestClient::SendWsBinary(std::span<const std::uint8_t> bytes) {
    if (ws_sock_ == world_net_detail::kInvalidHandle) return false;
    return world_net_detail::SendAll(ws_sock_, world_net_detail::EncodeWsBinaryFrame(bytes, true));
}

bool WorldHttpWsTestClient::ReceiveWsAnyFrame(
    std::uint8_t& out_opcode, std::vector<std::uint8_t>& out_payload, int timeout_ms
) {
    if (ws_sock_ == world_net_detail::kInvalidHandle) return false;
    while (true) {
        std::uint8_t op = 0;
        if (!world_net_detail::ReadWsFrameBytes(ws_sock_, op, out_payload, timeout_ms)) return false;
        if (op == 0x9u) {
            (void)world_net_detail::SendAll(ws_sock_, world_net_detail::EncodeWsFrameBytes(0xAu, out_payload, true));
            continue;
        }
        if (op == 0x8u) return false;
        if (op == 0x1u || op == 0x2u) {
            out_opcode = op;
            return true;
        }
    }
}

bool WorldHttpWsTestClient::ReceiveWsBinary(std::vector<std::uint8_t>& out_bytes, int timeout_ms) {
    if (ws_sock_ == world_net_detail::kInvalidHandle) return false;
    while (true) {
        std::uint8_t op = 0;
        if (!ReceiveWsAnyFrame(op, out_bytes, timeout_ms)) return false;
        if (op == 0x2u) return true;
    }
}

bool WorldHttpWsTestClient::ReceiveWsText(std::string& out_msg, int timeout_ms) {
    if (ws_sock_ == world_net_detail::kInvalidHandle) return false;
    while (true) {
        std::uint8_t op = 0;
        if (!world_net_detail::ReadWsFrame(ws_sock_, op, out_msg, timeout_ms)) return false;
        if (op == 0x9u) {
            (void)world_net_detail::SendAll(ws_sock_, world_net_detail::EncodeWsFrame(0xAu, out_msg, true));
            continue;
        }
        if (op == 0x1u) return true;
        if (op == 0x8u) return false;
    }
}

void WorldHttpWsTestClient::CloseWs() noexcept {
    const auto s = std::exchange(ws_sock_, world_net_detail::kInvalidHandle);
    if (s != world_net_detail::kInvalidHandle) {
        world_net_detail::CloseSocket(s);
    }
}

} // namespace worldloom::external
