#include "web/http_ws_server.hpp"
#include "web/http_chunked.hpp"
#include "web/http_origin_policy.hpp"
#include "web/connect_room.hpp"
#include "utils/logger.hpp"
#include "web_assets.hpp"

#include <arpa/inet.h>
#include <cctype>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

namespace openstation {

namespace {

// Compact RFC 3174 SHA-1 for WebSocket Sec-WebSocket-Accept handshake
void sha1_digest(const std::string& input, uint8_t out[20]) {
    uint32_t h0 = 0x67452301;
    uint32_t h1 = 0xEFCDAB89;
    uint32_t h2 = 0x98BADCFE;
    uint32_t h3 = 0x10325476;
    uint32_t h4 = 0xC3D2E1F0;

    std::vector<uint8_t> msg(input.begin(), input.end());
    uint64_t bit_len = static_cast<uint64_t>(msg.size()) * 8ULL;
    msg.push_back(0x80);
    while ((msg.size() % 64) != 56) msg.push_back(0x00);
    for (int i = 7; i >= 0; --i) {
        msg.push_back(static_cast<uint8_t>((bit_len >> (i * 8)) & 0xFF));
    }

    auto rotl = [](uint32_t x, int n) -> uint32_t {
        return (x << n) | (x >> (32 - n));
    };

    for (size_t off = 0; off < msg.size(); off += 64) {
        uint32_t w[80];
        for (int i = 0; i < 16; ++i) {
            w[i] = (static_cast<uint32_t>(msg[off + i * 4]) << 24) |
                   (static_cast<uint32_t>(msg[off + i * 4 + 1]) << 16) |
                   (static_cast<uint32_t>(msg[off + i * 4 + 2]) << 8) |
                   static_cast<uint32_t>(msg[off + i * 4 + 3]);
        }
        for (int i = 16; i < 80; ++i) {
            w[i] = rotl(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
        }
        uint32_t a = h0, b = h1, c = h2, d = h3, e = h4;
        for (int i = 0; i < 80; ++i) {
            uint32_t f = 0, k = 0;
            if (i < 20) { f = (b & c) | ((~b) & d); k = 0x5A827999; }
            else if (i < 40) { f = b ^ c ^ d; k = 0x6ED9EBA1; }
            else if (i < 60) { f = (b & c) | (b & d) | (c & d); k = 0x8F1BBCDC; }
            else { f = b ^ c ^ d; k = 0xCA62C1D6; }
            uint32_t temp = rotl(a, 5) + f + e + k + w[i];
            e = d;
            d = c;
            c = rotl(b, 30);
            b = a;
            a = temp;
        }
        h0 += a; h1 += b; h2 += c; h3 += d; h4 += e;
    }

    uint32_t hs[5] = {h0, h1, h2, h3, h4};
    for (int i = 0; i < 5; ++i) {
        out[i * 4 + 0] = static_cast<uint8_t>((hs[i] >> 24) & 0xFF);
        out[i * 4 + 1] = static_cast<uint8_t>((hs[i] >> 16) & 0xFF);
        out[i * 4 + 2] = static_cast<uint8_t>((hs[i] >> 8) & 0xFF);
        out[i * 4 + 3] = static_cast<uint8_t>(hs[i] & 0xFF);
    }
}

std::string base64_encode(const uint8_t* data, size_t len) {
    static const char* kTbl = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    out.reserve(((len + 2) / 3) * 4);
    for (size_t i = 0; i < len; i += 3) {
        uint32_t v = static_cast<uint32_t>(data[i]) << 16;
        if (i + 1 < len) v |= static_cast<uint32_t>(data[i + 1]) << 8;
        if (i + 2 < len) v |= static_cast<uint32_t>(data[i + 2]);
        out.push_back(kTbl[(v >> 18) & 0x3F]);
        out.push_back(kTbl[(v >> 12) & 0x3F]);
        out.push_back(i + 1 < len ? kTbl[(v >> 6) & 0x3F] : '=');
        out.push_back(i + 2 < len ? kTbl[v & 0x3F] : '=');
    }
    return out;
}

bool send_all(int fd, const void* buf, size_t len) {
    const uint8_t* p = static_cast<const uint8_t*>(buf);
    size_t sent = 0;
    while (sent < len) {
        ssize_t n = send(fd, p + sent, len - sent, MSG_NOSIGNAL);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return false;
        sent += static_cast<size_t>(n);
    }
    return true;
}

const char* status_text(int code) {
    switch (code) {
        case 200: return "OK";
        case 202: return "Accepted";
        case 204: return "No Content";
        case 304: return "Not Modified";
        case 401: return "Unauthorized";
        case 400: return "Bad Request";
        case 403: return "Forbidden";
        case 404: return "Not Found";
        case 405: return "Method Not Allowed";
        case 408: return "Request Timeout";
        case 409: return "Conflict";
        case 413: return "Payload Too Large";
        case 429: return "Too Many Requests";
        case 500: return "Internal Server Error";
        case 501: return "Not Implemented";
        case 502: return "Bad Gateway";
        case 503: return "Service Unavailable";
        default: return "OK";
    }
}

} // namespace

HttpWsServer::~HttpWsServer() {
    stop();
}

bool HttpWsServer::start(int port, ApiHandler api_cb, WsCmdHandler ws_cb) {
    if (running_.load()) stop();
    port_ = port;
    api_cb_ = std::move(api_cb);
    ws_cb_ = std::move(ws_cb);

    listen_fd_ = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (listen_fd_ < 0) {
        LOGE("HttpServer", "socket() failed: %s", strerror(errno));
        return false;
    }
    int opt = 1;
    setsockopt(listen_fd_, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));

    struct sockaddr_in addr {};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = INADDR_ANY;
    addr.sin_port = htons(static_cast<uint16_t>(port_));
    if (bind(listen_fd_, reinterpret_cast<struct sockaddr*>(&addr), sizeof(addr)) < 0) {
        LOGE("HttpServer", "bind(:%d) failed: %s", port_, strerror(errno));
        ::close(listen_fd_);
        listen_fd_ = -1;
        return false;
    }
    if (listen(listen_fd_, 16) < 0) {
        LOGE("HttpServer", "listen() failed: %s", strerror(errno));
        ::close(listen_fd_);
        listen_fd_ = -1;
        return false;
    }

    running_.store(true);
    accept_thread_ = std::thread(&HttpWsServer::accept_loop, this);
    LOGI("HttpServer", "Listening on http://0.0.0.0:%d", port_);
    return true;
}

void HttpWsServer::stop() {
    running_.store(false);
    if (listen_fd_ >= 0) {
        shutdown(listen_fd_, SHUT_RDWR);
    }
    if (accept_thread_.joinable()) accept_thread_.join();
    if (listen_fd_ >= 0) {
        ::close(listen_fd_);
        listen_fd_ = -1;
    }
    {
        std::lock_guard<std::mutex> lk(ws_mu_);
        for (const auto& c : ws_clients_) {
            c->dead = true;
            if (c->fd >= 0) shutdown(c->fd, SHUT_RDWR);
        }
        ws_clients_.clear();
        ws_client_count_.store(0, std::memory_order_relaxed);
    }
    std::vector<std::shared_ptr<ConnSlot>> all_conns;
    {
        std::lock_guard<std::mutex> lk(conn_mu_);
        for (const auto& s : conns_) {
            if (s->fd >= 0) shutdown(s->fd, SHUT_RDWR);
        }
        all_conns.swap(conns_);
    }
    for (auto& s : all_conns) {
        if (s->thr.joinable()) s->thr.join();
    }
}

void HttpWsServer::accept_loop() {
    while (running_.load()) {
        struct sockaddr_in ca {};
        socklen_t cl = sizeof(ca);
        int cfd = accept4(listen_fd_, reinterpret_cast<struct sockaddr*>(&ca), &cl, SOCK_CLOEXEC);
        if (cfd < 0) {
            if (errno == EINTR) continue;
            if (!running_.load()) break;
            usleep(50000);
            continue;
        }
        int nodelay = 1;
        setsockopt(cfd, IPPROTO_TCP, TCP_NODELAY, &nodelay, sizeof(nodelay));

        std::vector<std::shared_ptr<ConnSlot>> reaped;
        {
            std::lock_guard<std::mutex> lk(conn_mu_);
            for (auto it = conns_.begin(); it != conns_.end();) {
                if ((*it)->finished.load()) {
                    reaped.push_back(std::move(*it));
                    it = conns_.erase(it);
                } else {
                    ++it;
                }
            }
            if (!running_.load() || conns_.size() >= 64) {
                ::close(cfd);
            } else {
                auto slot = std::make_shared<ConnSlot>();
                slot->fd = cfd;
                try {
                    slot->thr = std::thread(&HttpWsServer::handle_connection, this, slot);
                    conns_.push_back(std::move(slot));
                } catch (const std::exception& e) {
                    LOGW("HttpServer", "Failed to spawn connection thread: %s", e.what());
                    ::close(cfd);
                }
            }
        }
        for (auto& r : reaped) {
            if (r->thr.joinable()) r->thr.join();
        }
    }
}

void HttpWsServer::remove_ws_client(int cfd) {
    std::shared_ptr<WsClient> removed;
    {
        std::lock_guard<std::mutex> lk(ws_mu_);
        for (auto it = ws_clients_.begin(); it != ws_clients_.end(); ++it) {
            if ((*it)->fd == cfd) {
                removed = *it;
                ws_clients_.erase(it);
                ws_client_count_.store(ws_clients_.size(), std::memory_order_relaxed);
                break;
            }
        }
    }
    if (removed) {
        // Wait out any in-flight broadcast so it cannot write to cfd after it is closed and reused.
        std::lock_guard<std::mutex> slk(removed->send_mu);
        removed->dead = true;
    }
}

bool HttpWsServer::send_ws_frame(int fd, uint8_t opcode, const uint8_t* data, size_t len) {
    uint8_t hdr[10];
    size_t hlen = 0;
    hdr[0] = static_cast<uint8_t>(0x80 | (opcode & 0x0F));
    if (len <= 125) {
        hdr[1] = static_cast<uint8_t>(len);
        hlen = 2;
    } else if (len <= 65535) {
        hdr[1] = 126;
        hdr[2] = static_cast<uint8_t>((len >> 8) & 0xFF);
        hdr[3] = static_cast<uint8_t>(len & 0xFF);
        hlen = 4;
    } else {
        hdr[1] = 127;
        for (int i = 0; i < 8; ++i) {
            hdr[2 + i] = static_cast<uint8_t>((static_cast<uint64_t>(len) >> ((7 - i) * 8)) & 0xFF);
        }
        hlen = 10;
    }
    if (!send_all(fd, hdr, hlen)) return false;
    if (len > 0 && !send_all(fd, data, len)) return false;
    return true;
}

void HttpWsServer::broadcast_ws_frame(uint8_t opcode, const uint8_t* data, size_t len, bool audio_only) {
    std::vector<std::shared_ptr<WsClient>> snap;
    {
        std::lock_guard<std::mutex> lk(ws_mu_);
        snap.reserve(ws_clients_.size());
        for (const auto& c : ws_clients_) {
            if (c->dead) continue;
            if (audio_only && !c->want_audio) continue;
            snap.push_back(c);
        }
    }
    if (snap.empty()) return;

    uint8_t hdr[10];
    size_t hlen = 0;
    hdr[0] = static_cast<uint8_t>(0x80 | (opcode & 0x0F));
    if (len < 126) {
        hdr[1] = static_cast<uint8_t>(len);
        hlen = 2;
    } else if (len <= 65535) {
        hdr[1] = 126;
        hdr[2] = static_cast<uint8_t>((len >> 8) & 0xFF);
        hdr[3] = static_cast<uint8_t>(len & 0xFF);
        hlen = 4;
    } else {
        hdr[1] = 127;
        for (int i = 0; i < 8; ++i) {
            hdr[2 + i] = static_cast<uint8_t>((static_cast<uint64_t>(len) >> ((7 - i) * 8)) & 0xFF);
        }
        hlen = 10;
    }
    std::vector<uint8_t> pkt(hlen + len);
    std::memcpy(pkt.data(), hdr, hlen);
    if (len > 0) std::memcpy(pkt.data() + hlen, data, len);

    std::vector<const WsClient*> failed_clients;
    for (const auto& c : snap) {
        std::unique_lock<std::mutex> slk(c->send_mu, std::try_to_lock);
        if (!slk.owns_lock() || c->dead) continue;
        // Non-blocking frame send so slow/stalled browser tabs never stall daemon loops or capture.
        size_t off = 0;
        while (off < pkt.size()) {
            ssize_t w = ::send(c->fd, pkt.data() + off, pkt.size() - off, MSG_NOSIGNAL | MSG_DONTWAIT);
            if (w > 0) {
                off += static_cast<size_t>(w);
                continue;
            }
            if (w < 0 && errno == EINTR) continue;
            if (w < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
                if (off == 0) {
                    // Socket send buffer full before any header bytes went out: drop frame cleanly.
                    break;
                }
                // Partial frame already on the wire: give up to 150 ms to finish so WS framing stays intact.
                struct pollfd pfd {c->fd, POLLOUT, 0};
                int pr = ::poll(&pfd, 1, 150);
                if (pr > 0 || (pr < 0 && errno == EINTR)) continue;
            }
            c->dead = true;
            shutdown(c->fd, SHUT_RDWR);
            failed_clients.push_back(c.get());
            break;
        }
    }
    if (!failed_clients.empty()) {
        std::lock_guard<std::mutex> lk(ws_mu_);
        for (auto it = ws_clients_.begin(); it != ws_clients_.end();) {
            bool rem = false;
            for (const WsClient* fc : failed_clients) {
                if (it->get() == fc) {
                    rem = true;
                    break;
                }
            }
            if (rem) it = ws_clients_.erase(it);
            else ++it;
        }
        ws_client_count_.store(ws_clients_.size(), std::memory_order_relaxed);
    }
}

void HttpWsServer::broadcast_ws_text(const std::string& text) {
    broadcast_ws_frame(0x01, reinterpret_cast<const uint8_t*>(text.data()), text.size(), false);
}

void HttpWsServer::broadcast_ws_audio(const int16_t* pcm, size_t samples) {
    if (!pcm || samples == 0) return;
    broadcast_ws_frame(0x02, reinterpret_cast<const uint8_t*>(pcm), samples * sizeof(int16_t), true);
}

size_t HttpWsServer::ws_client_count() const {
    return ws_client_count_.load(std::memory_order_relaxed);
}

void HttpWsServer::handle_connection(std::shared_ptr<ConnSlot> slot) {
    int cfd = slot->fd;
    std::shared_ptr<WsClient> ws_client;
    struct Guard {
        HttpWsServer* srv;
        std::shared_ptr<ConnSlot> s;
        std::shared_ptr<WsClient>* wc;
        int fd;
        std::string upload_tmp_file;
        ~Guard() {
            if (!upload_tmp_file.empty()) {
                ::unlink(upload_tmp_file.c_str());
            }
            std::unique_lock<std::mutex> ws_lock;
            if (wc && *wc) {
                ws_lock = std::unique_lock<std::mutex>((*wc)->send_mu);
                (*wc)->dead = true;
            }
            {
                std::lock_guard<std::mutex> lk(srv->conn_mu_);
                s->fd = -1;
            }
            ::close(fd);
            s->finished.store(true);
        }
    } guard{this, slot, &ws_client, cfd, ""};

    struct timeval tv {10, 0};
    setsockopt(cfd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    struct timeval stv {2, 0};
    setsockopt(cfd, SOL_SOCKET, SO_SNDTIMEO, &stv, sizeof(stv));

    auto recv_with_deadline = [&](void* dst, size_t cap, std::chrono::steady_clock::time_point dl) -> ssize_t {
        while (running_.load()) {
            auto left = std::chrono::duration_cast<std::chrono::milliseconds>(
                dl - std::chrono::steady_clock::now()).count();
            if (left <= 0) return -2; // timeout
            struct pollfd pfd {cfd, POLLIN, 0};
            int pr = ::poll(&pfd, 1, static_cast<int>(std::min<int64_t>(1000, left)));
            if (pr < 0) {
                if (errno == EINTR) continue;
                return -1;
            }
            if (pr == 0) continue;
            ssize_t r = ::recv(cfd, dst, cap, 0);
            if (r < 0 && errno == EINTR) continue;
            return r;
        }
        return -1;
    };

    const auto hdr_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    std::string raw;
    raw.reserve(2048);
    char tmp[2048];
    size_t hdr_end = std::string::npos;
    while (running_.load() && raw.size() < 32768) {
        ssize_t n = recv_with_deadline(tmp, sizeof(tmp), hdr_deadline);
        if (n <= 0) return;
        raw.append(tmp, static_cast<size_t>(n));
        hdr_end = raw.find("\r\n\r\n");
        if (hdr_end != std::string::npos) break;
    }
    if (hdr_end == std::string::npos) return;

    std::string hdr_block = raw.substr(0, hdr_end);
    std::string leftover = raw.substr(hdr_end + 4);

    // Parse request line
    size_t line_end = hdr_block.find("\r\n");
    std::string req_line = line_end == std::string::npos ? hdr_block : hdr_block.substr(0, line_end);
    size_t sp1 = req_line.find(' ');
    size_t sp2 = sp1 != std::string::npos ? req_line.find(' ', sp1 + 1) : std::string::npos;
    if (sp1 == std::string::npos || sp2 == std::string::npos) return;

    HttpRequest req;
    sockaddr_in peer_addr{};
    socklen_t peer_len = sizeof(peer_addr);
    req.loopback = getpeername(cfd, reinterpret_cast<sockaddr*>(&peer_addr), &peer_len) == 0 &&
                   peer_addr.sin_family == AF_INET && (ntohl(peer_addr.sin_addr.s_addr) >> 24) == 127;
    req.method = req_line.substr(0, sp1);
    std::string full_uri = req_line.substr(sp1 + 1, sp2 - sp1 - 1);
    size_t qm = full_uri.find('?');
    if (qm == std::string::npos) {
        req.path = full_uri;
    } else {
        req.path = full_uri.substr(0, qm);
        req.query = full_uri.substr(qm + 1);
    }

    // Parse headers
    size_t content_length = 0;
    bool invalid_content_length = false;
    bool is_chunked = false;
    bool expect_continue = false;
    bool is_ws = false;
    std::string ws_key;
    std::string ws_protocol;
    size_t pos = line_end == std::string::npos ? hdr_block.size() : line_end + 2;
    while (pos < hdr_block.size()) {
        size_t next = hdr_block.find("\r\n", pos);
        if (next == std::string::npos) next = hdr_block.size();
        std::string hline = hdr_block.substr(pos, next - pos);
        size_t colon = hline.find(':');
        if (colon != std::string::npos) {
            std::string k = hline.substr(0, colon);
            std::string v = hline.substr(colon + 1);
            for (char& c : k) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            while (!v.empty() && (v.front() == ' ' || v.front() == '\t')) v.erase(v.begin());
            while (!v.empty() && (v.back() == ' ' || v.back() == '\t')) v.pop_back();
            if (k == "content-length") {
                if (v.empty() || v.front() == '-') {
                    invalid_content_length = true;
                } else {
                    char* endp = nullptr;
                    errno = 0;
                    unsigned long long clv = std::strtoull(v.c_str(), &endp, 10);
                    if (!endp || *endp != '\0' || errno != 0 || clv > std::numeric_limits<size_t>::max()) invalid_content_length = true;
                    else content_length = static_cast<size_t>(clv);
                }
            } else if (k == "transfer-encoding") {
                std::string lv = v;
                for (char& c : lv) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
                if (lv.find("chunked") != std::string::npos) is_chunked = true;
            } else if (k == "expect") {
                std::string lv = v;
                for (char& c : lv) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
                if (lv.find("100-continue") != std::string::npos) expect_continue = true;
            } else if (k == "host") {
                req.host = v;
            } else if (k == "origin") {
                req.origin = v;
            } else if (k == "content-type") {
                req.content_type = v;
            } else if (k == "if-none-match") {
                req.if_none_match = v;
            } else if (k == "upgrade") {
                for (char& c : v) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
                if (v.find("websocket") != std::string::npos) is_ws = true;
            } else if (k == "sec-websocket-key") {
                ws_key = v;
            } else if (k == "sec-websocket-protocol") {
                ws_protocol = v;
            }
        }
        pos = next + 2;
    }

    auto write_http_response = [&](const HttpResponse& r) {
        const bool suppress_body = (req.method == "HEAD" || r.status == 204 || r.status == 304);
        std::string hdr =
            "HTTP/1.1 " + std::to_string(r.status) + " " + status_text(r.status) + "\r\n";
        if (r.status != 204 && r.status != 304) {
            hdr += "Content-Type: " + r.content_type + "\r\n";
            hdr += "Content-Length: " + std::to_string(r.body.size()) + "\r\n";
        }
        hdr += "Cache-Control: " + (r.cache_control.empty() ? std::string("no-store") : r.cache_control) + "\r\n";
        if (!r.attachment_name.empty()) {
            hdr += "Content-Disposition: attachment; filename=\"" + r.attachment_name + "\"\r\n";
            hdr += "X-Content-Type-Options: nosniff\r\n";
        }
        if (!r.etag.empty()) {
            hdr += "ETag: " + r.etag + "\r\n";
        }
        hdr += "Connection: close\r\n\r\n";
        send_all(cfd, hdr.data(), hdr.size());
        if (!suppress_body && !r.body.empty()) {
            send_all(cfd, r.body.data(), r.body.size());
        }
    };

    if (invalid_content_length) {
        write_http_response(HttpResponse::json("{\"error\":\"invalid content-length\"}", 400));
        return;
    }

    // WebSocket upgrade path
    // An explicitly opened audio receiver accepts a paired controller on another
    // station or a local PC. Never register its socket for normal WS traffic.
    const bool room = req.path == "/connect-stream" && connect_room && connect_room->enabled();
    if (is_ws && (req.path == "/ws" || room) && !ws_key.empty()) {
        if (!room && !is_allowed_same_origin(req.origin, req.host)) {
            write_http_response(HttpResponse::json("{\"error\":\"forbidden origin\"}", 403));
            return;
        }
        static const char* kGuid = "258EAFA5-E914-47DA-95CA-C5AB0DC85B11";
        uint8_t digest[20];
        sha1_digest(ws_key + kGuid, digest);
        std::string accept_key = base64_encode(digest, 20);
        std::string resp =
            "HTTP/1.1 101 Switching Protocols\r\n"
            "Upgrade: websocket\r\n"
            "Connection: Upgrade\r\n"
            "Sec-WebSocket-Accept: " + accept_key + "\r\n";
        if (!ws_protocol.empty()) {
            resp += "Sec-WebSocket-Protocol: " + ws_protocol + "\r\n";
        }
        resp += "\r\n";
        if (!send_all(cfd, resp.data(), resp.size())) return;
        struct timeval notv {0, 0};
        setsockopt(cfd, SOL_SOCKET, SO_RCVTIMEO, &notv, sizeof(notv));

        ws_client = std::make_shared<WsClient>();
        ws_client->fd = cfd;
        if (!room) {
            std::lock_guard<std::mutex> lk(ws_mu_);
            ws_clients_.push_back(ws_client);
            ws_client_count_.store(ws_clients_.size(), std::memory_order_relaxed);
        }

        // Read client WS frames with idle heartbeat so half-open sockets are reaped cleanly
        bool awaiting_pong = false;
        bool paired = false;
        size_t leftover_pos = 0;
        auto recv_exact_ws = [&](uint8_t* dst, size_t n, bool allow_idle_ping) -> bool {
            size_t got = 0;
            if (leftover_pos < leftover.size()) {
                const size_t avail = leftover.size() - leftover_pos;
                const size_t take = std::min(avail, n);
                std::memcpy(dst, leftover.data() + leftover_pos, take);
                leftover_pos += take;
                got += take;
                if (leftover_pos == leftover.size()) {
                    leftover.clear();
                    leftover_pos = 0;
                }
            }
            while (got < n && running_.load()) {
                struct pollfd pfd {cfd, POLLIN, 0};
                const int wait_ms = room ? (paired ? 12000 : 4000) : (allow_idle_ping && got == 0) ? (awaiting_pong ? 15000 : 45000) : 15000;
                int pr = ::poll(&pfd, 1, wait_ms);
                if (pr < 0) {
                    if (errno == EINTR) continue;
                    return false;
                }
                if (pr == 0) {
                    if (!room && allow_idle_ping && got == 0 && !awaiting_pong) {
                        std::lock_guard<std::mutex> slk(ws_client->send_mu);
                        if (ws_client->dead || !send_ws_frame(cfd, 0x09, nullptr, 0)) {
                            ws_client->dead = true;
                            return false;
                        }
                        awaiting_pong = true;
                        continue;
                    }
                    return false;
                }
                ssize_t r = recv(cfd, dst + got, n - got, 0);
                if (r <= 0) {
                    if (r < 0 && errno == EINTR) continue;
                    return false;
                }
                awaiting_pong = false;
                got += static_cast<size_t>(r);
            }
            return got == n;
        };

        std::string frag_buf;
        uint8_t frag_opcode = 0;
        while (running_.load()) {
            uint8_t b[2];
            if (!recv_exact_ws(b, 2, true)) break;
            const bool fin = (b[0] & 0x80) != 0;
            uint8_t opcode = b[0] & 0x0F;
            bool masked = (b[1] & 0x80) != 0;
            uint64_t plen = b[1] & 0x7F;
            if (plen == 126) {
                uint8_t ext[2];
                if (!recv_exact_ws(ext, 2, false)) break;
                plen = (static_cast<uint64_t>(ext[0]) << 8) | ext[1];
            } else if (plen == 127) {
                uint8_t ext[8];
                if (!recv_exact_ws(ext, 8, false)) break;
                plen = 0;
                for (int i = 0; i < 8; ++i) plen = (plen << 8) | ext[i];
            }
            if (plen > 262144) break;
            if (room && (!masked || !fin || (b[0]&0x70) || plen>15368 ||
                         (!paired && (opcode!=1 || plen>128)))) break;

            uint8_t mask[4] = {0};
            if (masked && !recv_exact_ws(mask, 4, false)) break;
            std::string pl(static_cast<size_t>(plen), '\0');
            if (plen > 0 && !recv_exact_ws(reinterpret_cast<uint8_t*>(&pl[0]), static_cast<size_t>(plen), false)) break;
            if (masked) {
                for (size_t i = 0; i < pl.size(); ++i) pl[i] ^= static_cast<char>(mask[i % 4]);
            }

            if (opcode == 0x08) { // close
                break;
            } else if (opcode == 0x09) { // ping -> pong
                std::lock_guard<std::mutex> slk(ws_client->send_mu);
                if (!ws_client->dead) {
                    const size_t pong_len = std::min<size_t>(pl.size(), 125);
                    if (!send_ws_frame(cfd, 0x0A, reinterpret_cast<const uint8_t*>(pl.data()), pong_len)) {
                        ws_client->dead = true;
                        break;
                    }
                }
            } else if (opcode == 0x0A) { // pong
                awaiting_pong = false;
            } else if (room) {
                std::string answer;
                if ((opcode!=1&&opcode!=2)||!connect_room->message(cfd,opcode==2,pl,answer,ConnectRoom::clock_ms()))break;
                paired=true;
                if(!answer.empty()&&!send_ws_frame(cfd,1,reinterpret_cast<const uint8_t*>(answer.data()),answer.size()))break;
            } else {
                // Reassemble RFC 6455 fragmented text frames cleanly (bounded at 262144 bytes).
                if (opcode == 0x00) {
                    if (frag_opcode == 0) break;
                    if (frag_buf.size() + pl.size() > 262144) break;
                    frag_buf.append(pl);
                    if (!fin) continue;
                    pl = std::move(frag_buf);
                    frag_buf.clear();
                    opcode = frag_opcode;
                    frag_opcode = 0;
                } else if (frag_opcode != 0) {
                    // RFC 6455 §5.4: interleaved non-control data frame during fragmentation is a protocol error
                    break;
                } else if (!fin) {
                    frag_opcode = opcode;
                    frag_buf = std::move(pl);
                    continue;
                }
                if (opcode == 0x01) {
                    if (pl.find("\"mic_audio\"") != std::string::npos) {
                        bool en = pl.find("true") != std::string::npos;
                        std::lock_guard<std::mutex> lk(ws_mu_);
                        ws_client->want_audio = en;
                    } else if (ws_cb_) {
                        ws_cb_(pl);
                    }
                }
            }
        }
        if(room)connect_room->disconnect(cfd);
        else remove_ws_client(cfd);
        return;
    }

    // Graceful early error close: half-close write side and briefly drain unread
    // client upload bytes so Linux sends FIN instead of TCP RST (preserving HTTP error status).
    auto write_early_error = [&](const HttpResponse& r) {
        write_http_response(r);
        ::shutdown(cfd, SHUT_WR);
        const auto drain_dl = std::chrono::steady_clock::now() + std::chrono::milliseconds(150);
        char discard[4096];
        size_t drained = 0;
        while (drained < 262144 && std::chrono::steady_clock::now() < drain_dl) {
            struct pollfd pfd {cfd, POLLIN, 0};
            if (::poll(&pfd, 1, 25) <= 0) break;
            ssize_t n = ::recv(cfd, discard, sizeof(discard), MSG_DONTWAIT);
            if (n <= 0) break;
            drained += static_cast<size_t>(n);
        }
    };

    // Reject unauthorized cross-origin mutating API requests BEFORE reading or staging huge bodies to flash.
    if (req.method != "OPTIONS" && req.path.rfind("/api/", 0) == 0 && api_cb_) {
        const bool is_mutating = (req.method != "GET" && req.method != "HEAD");
        if (is_mutating && !is_allowed_same_origin(req.origin, req.host)) {
            LOGW("HttpServer", "Rejected %s %s: origin='%s' host='%s'",
                 req.method.c_str(), req.path.c_str(), req.origin.c_str(), req.host.c_str());
            write_early_error(HttpResponse::json("{\"error\":\"forbidden origin\"}", 403));
            return;
        }
    }

    // Read remaining HTTP POST body with bounded reserve / temp-file streaming
    const size_t max_body = (req.method == "POST" && req.path == "/api/apps/install")
                                ? (160ULL * 1024ULL * 1024ULL)
                                : ((req.method == "POST" && req.path == "/api/bootanim/upload")
                                       ? (24ULL * 1024ULL * 1024ULL)
                                       : ((req.method == "POST" && req.path == "/api/screensaver/background")
                                              ? (8ULL * 1024ULL * 1024ULL)
                                              : ((req.method == "POST" && req.path == "/api/apps/upload/chunk")
                                                     ? (4ULL * 1024ULL * 1024ULL)
                                                     : 2097152ULL)));
    if (!is_chunked && content_length > max_body) {
        char ebuf[96];
        snprintf(ebuf, sizeof(ebuf), "{\"error\":\"file too large (max %llu MB)\"}", max_body / (1024ULL * 1024ULL));
        write_early_error(HttpResponse::json(ebuf, 413));
        return;
    }

    if (expect_continue && leftover.empty()) {
        static const char kContinue[] = "HTTP/1.1 100 Continue\r\n\r\n";
        if (!send_all(cfd, kContinue, sizeof(kContinue) - 1)) return;
    }

    const bool is_large_upload = is_chunked || content_length > 262144 ||
                                 (req.method == "POST" && (req.path == "/api/apps/install" ||
                                                           req.path == "/api/bootanim/upload" ||
                                                           req.path == "/api/screensaver/background" ||
                                                           req.path == "/api/apps/upload/chunk"));
    const auto body_deadline = std::chrono::steady_clock::now() +
                               std::chrono::seconds(is_large_upload ? 180 : 15);
    if (!is_chunked && leftover.size() > content_length) leftover.resize(content_length);

    if (req.method == "POST" && req.path == "/api/apps/install" && (is_chunked || content_length > 0)) {
        static std::atomic<uint64_t> upload_seq{0};
        ::mkdir("/data/local/openstation/app_upload_tmp", 0755);
        std::string ufile = "/data/local/openstation/app_upload_tmp/upload_" +
                            std::to_string(upload_seq.fetch_add(1) + 1) + ".apk";
        FILE* fp = ::fopen(ufile.c_str(), "wbe");
        if (!fp) {
            write_early_error(HttpResponse::json("{\"ok\":false,\"error\":\"failed to open upload staging file\"}", 500));
            return;
        }
        guard.upload_tmp_file = ufile;
        size_t written = 0;
        if (is_chunked) {
            auto rd = [&](void* dst, size_t cap) -> ssize_t {
                return recv_with_deadline(dst, cap, body_deadline);
            };
            auto sink = [&](const char* data, size_t len) -> bool {
                return ::fwrite(data, 1, len, fp) == len;
            };
            const ChunkedStatus cst = read_chunked_body(rd, leftover, max_body, sink, written);
            const bool flush_ok = (::fflush(fp) == 0 && ::fsync(::fileno(fp)) == 0);
            const bool close_ok = (::fclose(fp) == 0);
            if (cst == ChunkedStatus::TooLarge) {
                char ebuf[96];
                snprintf(ebuf, sizeof(ebuf), "{\"ok\":false,\"error\":\"file too large (max %llu MB)\"}",
                         max_body / (1024ULL * 1024ULL));
                write_early_error(HttpResponse::json(ebuf, 413));
                return;
            }
            if (cst == ChunkedStatus::Timeout) {
                write_early_error(HttpResponse::json("{\"ok\":false,\"error\":\"upload timeout\"}", 408));
                return;
            }
            if (cst == ChunkedStatus::SinkError || !flush_ok || !close_ok) {
                write_early_error(HttpResponse::json("{\"ok\":false,\"error\":\"disk write failed\"}", 500));
                return;
            }
            if (cst != ChunkedStatus::Ok) {
                write_early_error(HttpResponse::json("{\"ok\":false,\"error\":\"incomplete or malformed chunked upload\"}", 400));
                return;
            }
            req.body_file = ufile;
        } else {
            if (!leftover.empty()) {
                if (::fwrite(leftover.data(), 1, leftover.size(), fp) != leftover.size()) {
                    ::fclose(fp);
                    write_early_error(HttpResponse::json("{\"ok\":false,\"error\":\"disk write failed\"}", 500));
                    return;
                }
                written += leftover.size();
                leftover.clear();
            }
            std::vector<char> io_buf(65536);
            bool io_err = false;
            bool io_timeout = false;
            while (written < content_length && running_.load()) {
                size_t want = std::min(io_buf.size(), content_length - written);
                ssize_t n = recv_with_deadline(io_buf.data(), want, body_deadline);
                if (n == -2) { io_timeout = true; break; }
                if (n <= 0) { io_err = true; break; }
                if (::fwrite(io_buf.data(), 1, static_cast<size_t>(n), fp) != static_cast<size_t>(n)) {
                    io_err = true;
                    break;
                }
                written += static_cast<size_t>(n);
            }
            const bool flush_ok = (::fflush(fp) == 0 && ::fsync(::fileno(fp)) == 0);
            const bool close_ok = (::fclose(fp) == 0);
            if (io_timeout) {
                write_early_error(HttpResponse::json("{\"ok\":false,\"error\":\"upload timeout\"}", 408));
                return;
            }
            if (!flush_ok || !close_ok) {
                write_early_error(HttpResponse::json("{\"ok\":false,\"error\":\"disk write failed\"}", 500));
                return;
            }
            if (io_err || written != content_length) {
                write_early_error(HttpResponse::json("{\"ok\":false,\"error\":\"incomplete request body\"}", 400));
                return;
            }
            req.body_file = ufile;
        }
    } else if (is_chunked) {
        size_t total = 0;
        auto rd = [&](void* dst, size_t cap) -> ssize_t {
            return recv_with_deadline(dst, cap, body_deadline);
        };
        auto sink = [&](const char* data, size_t len) -> bool {
            req.body.append(data, len);
            return true;
        };
        const ChunkedStatus cst = read_chunked_body(rd, leftover, max_body, sink, total);
        if (cst == ChunkedStatus::TooLarge) {
            char ebuf[96];
            snprintf(ebuf, sizeof(ebuf), "{\"error\":\"file too large (max %llu MB)\"}",
                     max_body / (1024ULL * 1024ULL));
            write_early_error(HttpResponse::json(ebuf, 413));
            return;
        }
        if (cst == ChunkedStatus::Timeout) {
            write_early_error(HttpResponse::json("{\"error\":\"request body timeout\"}", 408));
            return;
        }
        if (cst != ChunkedStatus::Ok) {
            write_early_error(HttpResponse::json("{\"error\":\"incomplete or malformed chunked body\"}", 400));
            return;
        }
    } else {
        req.body = std::move(leftover);
        if (content_length > req.body.size()) {
            req.body.reserve(std::min<size_t>(content_length, 262144ULL));
        }
        std::vector<char> big_tmp(content_length > 262144 ? 32768 : 0);
        bool io_timeout = false;
        while (req.body.size() < content_length && running_.load()) {
            char* dst_ptr = big_tmp.empty() ? tmp : big_tmp.data();
            size_t dst_cap = big_tmp.empty() ? sizeof(tmp) : big_tmp.size();
            ssize_t n = recv_with_deadline(dst_ptr, std::min(dst_cap, content_length - req.body.size()), body_deadline);
            if (n == -2) { io_timeout = true; break; }
            if (n <= 0) break;
            req.body.append(dst_ptr, static_cast<size_t>(n));
        }
        if (io_timeout) {
            write_early_error(HttpResponse::json("{\"error\":\"request body timeout\"}", 408));
            return;
        }
        if (req.body.size() != content_length) {
            write_early_error(HttpResponse::json("{\"error\":\"incomplete request body\"}", 400));
            return;
        }
    }

    HttpResponse resp;
    if (req.method == "OPTIONS") {
        resp.status = 204;
    } else if (req.path.rfind("/api/", 0) == 0 && api_cb_) {
        const bool is_mutating = (req.method != "GET" && req.method != "HEAD");
        if (is_mutating && !is_allowed_same_origin(req.origin, req.host)) {
            LOGW("HttpServer", "Rejected %s %s: origin='%s' host='%s'",
                 req.method.c_str(), req.path.c_str(), req.origin.c_str(), req.host.c_str());
            resp = HttpResponse::json("{\"error\":\"forbidden origin\"}", 403);
        } else {
            resp = api_cb_(req);
        }
    } else {
        const auto* asset = web_assets::find(req.path);
        if (asset) {
            resp.etag = asset->etag ? asset->etag : "";
            // Revalidate every load (a cheap 304 on the LAN): after an OTA the browser must not keep
            // a 5-minute-old app.js next to a new index.html.
            resp.cache_control = "no-cache";
            resp.content_type = asset->mime;
            if (!req.if_none_match.empty() && !resp.etag.empty() && req.if_none_match == resp.etag) {
                resp.status = 304;
            } else {
                resp.status = 200;
                resp.body.assign(asset->data, asset->data + asset->size);
            }
        } else {
            resp = HttpResponse::json("{\"error\":\"not found\"}", 404);
        }
    }

    write_http_response(resp);
}

} // namespace openstation
