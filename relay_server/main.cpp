#include "crypto.hpp"
#include "json_util.hpp"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <signal.h>
#include <sys/socket.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <csignal>
#include <cstdio>
#include <cstring>
#include <iostream>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace {

std::atomic<bool> g_running{true};
std::string g_server_token;

void on_signal(int) {
    g_running.store(false);
}

void set_tcp_nodelay(int fd) {
    int one = 1;
    ::setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
    ::setsockopt(fd, SOL_SOCKET, SO_KEEPALIVE, &one, sizeof(one));
}

bool send_all(int fd, const void* buf, size_t len) {
    const uint8_t* p = static_cast<const uint8_t*>(buf);
    size_t sent = 0;
    while (sent < len) {
        ssize_t n = ::send(fd, p + sent, len - sent, 0);
        if (n <= 0) return false;
        sent += static_cast<size_t>(n);
    }
    return true;
}

bool send_line(int fd, const std::string& line) {
    std::string framed = line;
    if (framed.empty() || framed.back() != '\n') framed.push_back('\n');
    return send_all(fd, framed.data(), framed.size());
}

/* Returns: 1 = line read, 0 = timeout, -1 = EOF/error */
int recv_line_timeout(int fd, std::string& out_line, int timeout_ms, size_t max_len = 16384) {
    out_line.clear();
    auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
    while (out_line.size() < max_len) {
        auto now = std::chrono::steady_clock::now();
        int rem_ms = static_cast<int>(std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now).count());
        if (rem_ms <= 0) return 0;

        struct pollfd pfd{};
        pfd.fd = fd;
        pfd.events = POLLIN;
        int pr = ::poll(&pfd, 1, rem_ms);
        if (pr == 0) return 0;
        if (pr < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        if (pfd.revents & (POLLERR | POLLHUP | POLLNVAL)) {
            /* Drain any buffered byte before reporting EOF */
            if (!(pfd.revents & POLLIN)) return -1;
        }
        char ch = 0;
        ssize_t n = ::recv(fd, &ch, 1, 0);
        if (n <= 0) return -1;
        if (ch == '\n') {
            if (!out_line.empty() && out_line.back() == '\r') out_line.pop_back();
            return 1;
        }
        out_line.push_back(ch);
    }
    return -1;
}

bool verify_auth(const std::string& nonce, const std::string& subject_id, const std::string& provided_auth) {
    if (g_server_token.empty()) return true;
    std::string expected = lanhub::crypto::to_hex(
        lanhub::crypto::hmac_sha256(g_server_token, nonce + "|" + subject_id)
    );
    return lanhub::crypto::constant_time_equal(expected, provided_auth);
}

struct ControlClient {
    std::string device_id;
    std::string device_name;
    std::string os_name;
    std::string fp_short;
    std::string room;
    std::string public_ip;
    int fd = -1;
    std::mutex send_mutex;

    bool send_ctrl_line(const std::string& line) {
        std::lock_guard<std::mutex> lock(send_mutex);
        return fd >= 0 && send_line(fd, line);
    }
};

struct PendingTunnel {
    std::string tunnel_id;
    std::string from_id;
    std::string to_id;
    std::string room;
    int initiator_fd = -1;
    int responder_fd = -1;
    bool matched = false;
    bool cancelled = false;
    std::mutex mu;
    std::condition_variable cv;
};

class RelayServer {
public:
    void register_client(const std::shared_ptr<ControlClient>& client) {
        std::shared_ptr<ControlClient> old_client;
        {
            std::lock_guard<std::mutex> lock(mu_);
            auto it = clients_.find(client->device_id);
            if (it != clients_.end()) {
                old_client = it->second;
            }
            clients_[client->device_id] = client;
        }
        if (old_client && old_client != client && old_client->fd >= 0) {
            ::shutdown(old_client->fd, SHUT_RDWR);
        }
        std::printf("[+] Registered %s (%s, %s) from %s\n",
                    client->device_name.c_str(),
                    client->device_id.substr(0, 8).c_str(),
                    client->os_name.c_str(),
                    client->public_ip.c_str());
        std::fflush(stdout);
        broadcast_room_peers(client->room);
    }

    void unregister_client(const std::shared_ptr<ControlClient>& client) {
        bool removed = false;
        {
            std::lock_guard<std::mutex> lock(mu_);
            auto it = clients_.find(client->device_id);
            if (it != clients_.end() && it->second == client) {
                clients_.erase(it);
                removed = true;
            }
        }
        if (removed) {
            std::printf("[-] Disconnected %s (%s)\n",
                        client->device_name.c_str(),
                        client->device_id.substr(0, 8).c_str());
            std::fflush(stdout);
            broadcast_room_peers(client->room);
        }
    }

    void broadcast_room_peers(const std::string& room) {
        std::vector<std::shared_ptr<ControlClient>> room_clients;
        {
            std::lock_guard<std::mutex> lock(mu_);
            for (const auto& kv : clients_) {
                if (kv.second && kv.second->room == room) {
                    room_clients.push_back(kv.second);
                }
            }
        }

        std::string msg = "{\"type\":\"relay_peers\",\"peers\":[";
        bool first = true;
        for (const auto& c : room_clients) {
            if (!first) msg.push_back(',');
            first = false;
            msg.append("{\"device_id\":");
            msg.append(lanhub::json::quote(c->device_id));
            msg.append(",\"device_name\":");
            msg.append(lanhub::json::quote(c->device_name));
            msg.append(",\"os\":");
            msg.append(lanhub::json::quote(c->os_name));
            msg.append(",\"fp_short\":");
            msg.append(lanhub::json::quote(c->fp_short));
            msg.push_back('}');
        }
        msg.append("]}");

        for (const auto& c : room_clients) {
            c->send_ctrl_line(msg);
        }
    }

    void handle_tunnel_open(
        int init_fd,
        const std::string& tunnel_id,
        const std::string& from_id,
        const std::string& to_id,
        const std::string& room
    ) {
        std::shared_ptr<ControlClient> target;
        {
            std::lock_guard<std::mutex> lock(mu_);
            auto it = clients_.find(to_id);
            if (it != clients_.end() && it->second && it->second->room == room) {
                target = it->second;
            }
        }
        if (!target) {
            send_line(init_fd, "{\"type\":\"relay_error\",\"error\":\"peer_offline\"}");
            ::close(init_fd);
            return;
        }

        auto pt = std::make_shared<PendingTunnel>();
        pt->tunnel_id = tunnel_id;
        pt->from_id = from_id;
        pt->to_id = to_id;
        pt->room = room;
        pt->initiator_fd = init_fd;

        {
            std::lock_guard<std::mutex> lock(mu_);
            tunnels_[tunnel_id] = pt;
        }

        std::string incoming = "{\"type\":\"relay_incoming\",\"tunnel_id\":" +
                               lanhub::json::quote(tunnel_id) +
                               ",\"from_id\":" + lanhub::json::quote(from_id) + "}";
        if (!target->send_ctrl_line(incoming)) {
            remove_tunnel(tunnel_id);
            send_line(init_fd, "{\"type\":\"relay_error\",\"error\":\"notify_failed\"}");
            ::close(init_fd);
            return;
        }

        int resp_fd = -1;
        {
            std::unique_lock<std::mutex> lk(pt->mu);
            pt->cv.wait_for(lk, std::chrono::seconds(12), [&]() {
                return pt->matched || pt->cancelled || !g_running.load();
            });
            if (pt->matched && pt->responder_fd >= 0) {
                resp_fd = pt->responder_fd;
            }
        }
        remove_tunnel(tunnel_id);

        if (resp_fd < 0) {
            send_line(init_fd, "{\"type\":\"relay_error\",\"error\":\"accept_timeout\"}");
            ::close(init_fd);
            return;
        }

        if (!send_line(init_fd, "{\"type\":\"relay_ready\"}") ||
            !send_line(resp_fd, "{\"type\":\"relay_ready\"}")) {
            ::close(init_fd);
            ::close(resp_fd);
            return;
        }

        splice_bidirectional(init_fd, resp_fd);
        ::close(init_fd);
        ::close(resp_fd);
    }

    void handle_tunnel_accept(
        int resp_fd,
        const std::string& tunnel_id,
        const std::string& device_id,
        const std::string& room
    ) {
        std::shared_ptr<PendingTunnel> pt;
        {
            std::lock_guard<std::mutex> lock(mu_);
            auto it = tunnels_.find(tunnel_id);
            if (it != tunnels_.end()) {
                pt = it->second;
            }
        }
        if (!pt || pt->to_id != device_id || pt->room != room) {
            send_line(resp_fd, "{\"type\":\"relay_error\",\"error\":\"tunnel_not_found\"}");
            ::close(resp_fd);
            return;
        }
        {
            std::lock_guard<std::mutex> lk(pt->mu);
            if (pt->matched || pt->cancelled) {
                send_line(resp_fd, "{\"type\":\"relay_error\",\"error\":\"tunnel_already_matched\"}");
                ::close(resp_fd);
                return;
            }
            pt->responder_fd = resp_fd;
            pt->matched = true;
        }
        pt->cv.notify_one();
        /* Ownership of resp_fd is now transferred to handle_tunnel_open's splice thread */
    }

private:
    void remove_tunnel(const std::string& tunnel_id) {
        std::lock_guard<std::mutex> lock(mu_);
        tunnels_.erase(tunnel_id);
    }

    static void splice_bidirectional(int fd_a, int fd_b) {
        std::vector<uint8_t> buf(65536);
        struct pollfd pfds[2]{};
        pfds[0].fd = fd_a;
        pfds[0].events = POLLIN;
        pfds[1].fd = fd_b;
        pfds[1].events = POLLIN;

        while (g_running.load()) {
            int pr = ::poll(pfds, 2, 1000);
            if (pr == 0) continue;
            if (pr < 0) {
                if (errno == EINTR) continue;
                break;
            }
            for (int i = 0; i < 2; ++i) {
                int src = pfds[i].fd;
                int dst = pfds[1 - i].fd;
                if (pfds[i].revents & POLLIN) {
                    ssize_t n = ::recv(src, buf.data(), buf.size(), 0);
                    if (n <= 0) return;
                    if (!send_all(dst, buf.data(), static_cast<size_t>(n))) return;
                } else if (pfds[i].revents & (POLLERR | POLLHUP | POLLNVAL)) {
                    return;
                }
            }
        }
    }

    std::mutex mu_;
    std::map<std::string, std::shared_ptr<ControlClient>> clients_;
    std::map<std::string, std::shared_ptr<PendingTunnel>> tunnels_;
};

void handle_connection(RelayServer* server, int fd, std::string remote_ip) {
    set_tcp_nodelay(fd);

    std::string nonce = lanhub::crypto::generate_nonce_hex(16);
    std::string challenge = "{\"type\":\"relay_challenge\",\"nonce\":" +
                            lanhub::json::quote(nonce) +
                            ",\"auth_required\":" + (g_server_token.empty() ? "false" : "true") + "}";
    if (!send_line(fd, challenge)) {
        ::close(fd);
        return;
    }

    std::string first_line;
    if (recv_line_timeout(fd, first_line, 8000) != 1) {
        ::close(fd);
        return;
    }

    auto f = lanhub::json::parse_flat_object(first_line);
    std::string type = f["type"];
    std::string room = f["room"].empty() ? "default" : f["room"];
    std::string auth = f["auth"];

    if (type == "relay_register") {
        std::string dev_id = f["device_id"];
        if (dev_id.empty() || !verify_auth(nonce, dev_id, auth)) {
            send_line(fd, "{\"type\":\"relay_error\",\"error\":\"invalid_token\"}");
            ::close(fd);
            return;
        }
        auto client = std::make_shared<ControlClient>();
        client->device_id = dev_id;
        client->device_name = f["device_name"].empty() ? "Device" : f["device_name"];
        client->os_name = f["os"].empty() ? "unknown" : f["os"];
        client->fp_short = f["fp_short"];
        client->room = room;
        client->public_ip = remote_ip;
        client->fd = fd;

        if (!client->send_ctrl_line("{\"type\":\"relay_ok\"}")) {
            ::close(fd);
            return;
        }
        server->register_client(client);

        std::string line;
        while (g_running.load()) {
            int rc = recv_line_timeout(fd, line, 65000);
            if (rc <= 0) break;
            auto cf = lanhub::json::parse_flat_object(line);
            if (cf["type"] == "relay_ping") {
                if (!client->send_ctrl_line("{\"type\":\"relay_pong\"}")) break;
            }
        }
        server->unregister_client(client);
        ::close(fd);
        return;
    }

    if (type == "relay_open") {
        std::string tid = f["tunnel_id"];
        std::string from_id = f["from_id"];
        std::string to_id = f["to_id"];
        if (tid.empty() || from_id.empty() || to_id.empty() || !verify_auth(nonce, tid, auth)) {
            send_line(fd, "{\"type\":\"relay_error\",\"error\":\"invalid_token\"}");
            ::close(fd);
            return;
        }
        server->handle_tunnel_open(fd, tid, from_id, to_id, room);
        return;
    }

    if (type == "relay_accept") {
        std::string tid = f["tunnel_id"];
        std::string dev_id = f["device_id"];
        if (tid.empty() || dev_id.empty() || !verify_auth(nonce, tid, auth)) {
            send_line(fd, "{\"type\":\"relay_error\",\"error\":\"invalid_token\"}");
            ::close(fd);
            return;
        }
        server->handle_tunnel_accept(fd, tid, dev_id, room);
        return;
    }

    ::close(fd);
}

void print_usage(const char* prog) {
    std::printf(
        "Usage: %s [--bind 0.0.0.0] [--port 53320] [--token SECRET]\n\n"
        "LanHub Zero-Trust Encrypted Relay Server\n"
        "  --bind   Bind IPv4 address (default: 0.0.0.0)\n"
        "  --port   Listening TCP port (default: 53320)\n"
        "  --token  Optional room access secret (HMAC-SHA256 verified, recommended on public servers)\n",
        prog
    );
}

} // namespace

int main(int argc, char** argv) {
    std::string bind_addr = "0.0.0.0";
    uint16_t port = 53320;

    for (int i = 1; i < argc; ++i) {
        std::string arg = argv[i];
        if ((arg == "--port" || arg == "-p") && i + 1 < argc) {
            port = static_cast<uint16_t>(std::stoi(argv[++i]));
        } else if ((arg == "--bind" || arg == "-b") && i + 1 < argc) {
            bind_addr = argv[++i];
        } else if ((arg == "--token" || arg == "-t") && i + 1 < argc) {
            g_server_token = argv[++i];
        } else if (arg == "--help" || arg == "-h") {
            print_usage(argv[0]);
            return 0;
        }
    }

    ::signal(SIGPIPE, SIG_IGN);
    ::signal(SIGINT, on_signal);
    ::signal(SIGTERM, on_signal);

    int listen_fd = ::socket(AF_INET, SOCK_STREAM, 0);
    if (listen_fd < 0) {
        std::perror("socket");
        return 1;
    }
    int one = 1;
    ::setsockopt(listen_fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    if (::inet_pton(AF_INET, bind_addr.c_str(), &addr.sin_addr) != 1) {
        std::fprintf(stderr, "Invalid bind address: %s\n", bind_addr.c_str());
        ::close(listen_fd);
        return 1;
    }
    if (::bind(listen_fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) {
        std::perror("bind");
        ::close(listen_fd);
        return 1;
    }
    if (::listen(listen_fd, 128) != 0) {
        std::perror("listen");
        ::close(listen_fd);
        return 1;
    }

    std::printf("LanHub Relay Server listening on %s:%u (auth=%s)\n",
                bind_addr.c_str(),
                static_cast<unsigned>(port),
                g_server_token.empty() ? "room-isolated (no global token)" : "HMAC-SHA256 token required");
    std::fflush(stdout);

    RelayServer server;
    while (g_running.load()) {
        struct pollfd pfd{};
        pfd.fd = listen_fd;
        pfd.events = POLLIN;
        int pr = ::poll(&pfd, 1, 500);
        if (pr <= 0) continue;

        sockaddr_in peer_addr{};
        socklen_t len = sizeof(peer_addr);
        int client_fd = ::accept(listen_fd, reinterpret_cast<sockaddr*>(&peer_addr), &len);
        if (client_fd < 0) continue;

        char ip_buf[INET_ADDRSTRLEN]{};
        ::inet_ntop(AF_INET, &peer_addr.sin_addr, ip_buf, sizeof(ip_buf));
        std::string remote_ip = ip_buf;

        std::thread([&server, client_fd, remote_ip]() {
            handle_connection(&server, client_fd, remote_ip);
        }).detach();
    }

    ::close(listen_fd);
    std::printf("LanHub Relay Server stopped.\n");
    return 0;
}
