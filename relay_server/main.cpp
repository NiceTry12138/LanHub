#include "crypto.hpp"
#include "json_util.hpp"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <signal.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <csignal>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <deque>
#include <fstream>
#include <iostream>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

namespace {

struct SecurityConfig {
    int ban_threshold = 5;           /* auth/probe failures within window before ban */
    int failure_window_sec = 300;    /* sliding window (5 min) */
    int ban_minutes = 30;            /* 1st offense ban duration */
    int subnet_ban_distinct_ips = 3; /* >=3 banned IPs in same /24 -> ban /24 */
    int max_total_conns = 256;       /* global concurrent connection cap */
    int max_ip_conns = 16;           /* per-IP concurrent connection cap */
    int max_ip_rate_per_sec = 10;    /* per-IP new connections/sec */
    int handshake_timeout_ms = 4000; /* strict first-packet timeout */
    int auth_fail_tarpit_ms = 300;   /* slow down brute-force scripts */
    int tunnel_idle_sec = 1800;      /* close idle tunnels after 30 min */
    std::string ban_file;            /* optional persistent banlist file */
};

std::atomic<bool> g_running{true};
std::string g_server_token;
SecurityConfig g_sec_cfg;

void on_signal(int) {
    g_running.store(false);
}

std::string now_timestamp() {
    std::time_t t = std::time(nullptr);
    std::tm tm_buf{};
    localtime_r(&t, &tm_buf);
    char buf[32]{};
    std::strftime(buf, sizeof(buf), "%Y-%m-%d %H:%M:%S", &tm_buf);
    return buf;
}

int64_t now_epoch_sec() {
    return static_cast<int64_t>(
        std::chrono::duration_cast<std::chrono::seconds>(
            std::chrono::system_clock::now().time_since_epoch()
        ).count()
    );
}

std::string ipv4_subnet24(const std::string& ip) {
    size_t p1 = ip.find('.');
    if (p1 == std::string::npos) return {};
    size_t p2 = ip.find('.', p1 + 1);
    if (p2 == std::string::npos) return {};
    size_t p3 = ip.find('.', p2 + 1);
    if (p3 == std::string::npos) return {};
    return ip.substr(0, p3) + ".0/24";
}

class SecurityGuard {
public:
    explicit SecurityGuard(const SecurityConfig& cfg) : cfg_(cfg) {
        load_ban_file();
    }

    /* Fast pre-handshake check right after accept(): ban + rate limit + connection caps.
     * If true, caller MUST call release_connection(ip) when the connection finishes.
     */
    bool allow_and_acquire(const std::string& ip, std::string& reject_reason) {
        std::lock_guard<std::mutex> lock(mu_);
        int64_t now_sec = now_epoch_sec();
        auto steady_now = std::chrono::steady_clock::now();

        /* 1. Check active IP ban */
        auto bit = ip_bans_.find(ip);
        if (bit != ip_bans_.end()) {
            if (bit->second.expires_epoch > now_sec) {
                reject_reason = "banned_ip";
                return false;
            }
            /* Expired: keep offense_count for 24h escalation memory, clear active ban */
        }

        /* 2. Check active /24 subnet ban */
        std::string sub = ipv4_subnet24(ip);
        if (!sub.empty()) {
            auto sit = subnet_bans_.find(sub);
            if (sit != subnet_bans_.end()) {
                if (sit->second > now_sec) {
                    reject_reason = "banned_subnet";
                    return false;
                }
                subnet_bans_.erase(sit);
            }
        }

        /* 3. Per-IP connection rate limit (1-second sliding window) */
        auto& rate_q = ip_conn_rates_[ip];
        while (!rate_q.empty() && steady_now - rate_q.front() > std::chrono::seconds(1)) {
            rate_q.pop_front();
        }
        if (static_cast<int>(rate_q.size()) >= cfg_.max_ip_rate_per_sec) {
            reject_reason = "rate_limit";
            return false;
        }
        rate_q.push_back(steady_now);

        /* 4. Global & per-IP concurrent connection caps */
        if (active_total_ >= cfg_.max_total_conns) {
            reject_reason = "max_total_conns";
            return false;
        }
        if (active_per_ip_[ip] >= cfg_.max_ip_conns) {
            reject_reason = "max_ip_conns";
            return false;
        }

        ++active_total_;
        ++active_per_ip_[ip];
        return true;
    }

    void release_connection(const std::string& ip) {
        std::lock_guard<std::mutex> lock(mu_);
        if (active_total_ > 0) --active_total_;
        auto it = active_per_ip_.find(ip);
        if (it != active_per_ip_.end()) {
            if (it->second > 1) {
                --(it->second);
            } else {
                active_per_ip_.erase(it);
            }
        }
    }

    bool is_device_banned(const std::string& device_id) {
        if (device_id.empty()) return false;
        std::lock_guard<std::mutex> lock(mu_);
        auto it = device_bans_.find(device_id);
        if (it == device_bans_.end()) return false;
        if (it->second > now_epoch_sec()) return true;
        device_bans_.erase(it);
        return false;
    }

    void record_auth_success(const std::string& ip, const std::string& device_id) {
        std::lock_guard<std::mutex> lock(mu_);
        ip_failures_.erase(ip);
        if (!device_id.empty()) {
            device_failures_.erase(device_id);
        }
    }

    /* Record an auth failure or suspicious malformed probe. Triggers escalating bans when threshold hit. */
    void record_failure(const std::string& ip, const std::string& device_id, const std::string& reason) {
        bool banned_ip_now = false;
        int ip_offense = 0;
        int ip_ban_min = 0;
        int ip_fail_count = 0;

        bool banned_subnet_now = false;
        std::string subnet_banned;
        int subnet_ban_min = 0;

        bool banned_device_now = false;

        {
            std::lock_guard<std::mutex> lock(mu_);
            int64_t now_sec = now_epoch_sec();
            int64_t cutoff = now_sec - cfg_.failure_window_sec;

            /* Per-IP sliding failure window */
            auto& fq = ip_failures_[ip];
            while (!fq.empty() && fq.front() < cutoff) fq.pop_front();
            fq.push_back(now_sec);
            ip_fail_count = static_cast<int>(fq.size());

            if (ip_fail_count >= cfg_.ban_threshold) {
                fq.clear();
                auto& rec = ip_bans_[ip];
                if (now_sec - rec.last_ban_epoch > 86400) {
                    rec.offense_count = 0;
                }
                rec.offense_count += 1;
                ip_offense = rec.offense_count;

                /* Escalating ban duration: 1st = ban_minutes (30m), 2nd = 6x (3h), 3rd+ = 24h */
                if (rec.offense_count == 1) {
                    ip_ban_min = cfg_.ban_minutes;
                } else if (rec.offense_count == 2) {
                    ip_ban_min = std::max(cfg_.ban_minutes * 6, 180);
                } else {
                    ip_ban_min = 1440;
                }
                rec.last_ban_epoch = now_sec;
                rec.expires_epoch = now_sec + static_cast<int64_t>(ip_ban_min) * 60;
                banned_ip_now = true;

                /* Track distinct banned IPs per /24 subnet within last 1 hour */
                std::string sub = ipv4_subnet24(ip);
                if (!sub.empty()) {
                    auto& sub_map = subnet_strikes_[sub];
                    for (auto sit = sub_map.begin(); sit != sub_map.end();) {
                        if (now_sec - sit->second > 3600) sit = sub_map.erase(sit);
                        else ++sit;
                    }
                    sub_map[ip] = now_sec;
                    if (static_cast<int>(sub_map.size()) >= cfg_.subnet_ban_distinct_ips) {
                        subnet_ban_min = std::max(cfg_.ban_minutes * 2, 60);
                        subnet_bans_[sub] = now_sec + static_cast<int64_t>(subnet_ban_min) * 60;
                        sub_map.clear();
                        banned_subnet_now = true;
                        subnet_banned = sub;
                    }
                }
                save_ban_file_locked();
            }

            /* Per-device_id sliding failure window (catches attackers rotating proxy IPs) */
            if (!device_id.empty()) {
                auto& dq = device_failures_[device_id];
                while (!dq.empty() && dq.front() < cutoff) dq.pop_front();
                dq.push_back(now_sec);
                if (static_cast<int>(dq.size()) >= cfg_.ban_threshold) {
                    dq.clear();
                    device_bans_[device_id] = now_sec + static_cast<int64_t>(cfg_.ban_minutes) * 60;
                    banned_device_now = true;
                }
            }
        }

        std::string ts = now_timestamp();
        std::printf("[%s] [AUTH_FAIL] ip=%s reason=%s failures=%d/%d\n",
                    ts.c_str(), ip.c_str(), reason.c_str(), ip_fail_count, cfg_.ban_threshold);
        if (banned_ip_now) {
            std::printf("[%s] [BAN_IP] ip=%s offense=%d duration=%dm\n",
                        ts.c_str(), ip.c_str(), ip_offense, ip_ban_min);
        }
        if (banned_subnet_now) {
            std::printf("[%s] [BAN_SUBNET] subnet=%s duration=%dm\n",
                        ts.c_str(), subnet_banned.c_str(), subnet_ban_min);
        }
        if (banned_device_now) {
            std::printf("[%s] [BAN_DEVICE] device_id=%s duration=%dm\n",
                        ts.c_str(), device_id.substr(0, 12).c_str(), cfg_.ban_minutes);
        }
        std::fflush(stdout);
    }

private:
    struct BanRecord {
        int64_t expires_epoch = 0;
        int64_t last_ban_epoch = 0;
        int offense_count = 0;
    };

    void load_ban_file() {
        if (cfg_.ban_file.empty()) return;
        std::ifstream in(cfg_.ban_file);
        if (!in.is_open()) return;
        int64_t now_sec = now_epoch_sec();
        std::string line;
        int loaded_ips = 0, loaded_subnets = 0;
        while (std::getline(in, line)) {
            if (line.empty() || line[0] == '#') continue;
            std::istringstream ss(line);
            std::string kind, target;
            int64_t exp = 0;
            int offense = 1;
            if (ss >> kind >> target >> exp) {
                if (exp <= now_sec) continue;
                if (kind == "IP") {
                    ss >> offense;
                    ip_bans_[target] = BanRecord{exp, now_sec, std::max(1, offense)};
                    ++loaded_ips;
                } else if (kind == "SUBNET") {
                    subnet_bans_[target] = exp;
                    ++loaded_subnets;
                }
            }
        }
        if (loaded_ips > 0 || loaded_subnets > 0) {
            std::printf("[%s] [SECURITY] Loaded %d banned IPs and %d banned /24 subnets from %s\n",
                        now_timestamp().c_str(), loaded_ips, loaded_subnets, cfg_.ban_file.c_str());
            std::fflush(stdout);
        }
    }

    void save_ban_file_locked() const {
        if (cfg_.ban_file.empty()) return;
        int64_t now_sec = now_epoch_sec();
        std::ofstream out(cfg_.ban_file, std::ios::trunc);
        if (!out.is_open()) return;
        out << "# LanHub Relay persistent banlist (type target expire_epoch offense)\n";
        for (const auto& kv : ip_bans_) {
            if (kv.second.expires_epoch > now_sec) {
                out << "IP " << kv.first << " " << kv.second.expires_epoch << " " << kv.second.offense_count << "\n";
            }
        }
        for (const auto& kv : subnet_bans_) {
            if (kv.second > now_sec) {
                out << "SUBNET " << kv.first << " " << kv.second << "\n";
            }
        }
    }

    SecurityConfig cfg_;
    std::mutex mu_;
    int active_total_ = 0;
    std::map<std::string, int> active_per_ip_;
    std::map<std::string, std::deque<std::chrono::steady_clock::time_point>> ip_conn_rates_;
    std::map<std::string, std::deque<int64_t>> ip_failures_;
    std::map<std::string, BanRecord> ip_bans_;
    std::map<std::string, std::map<std::string, int64_t>> subnet_strikes_;
    std::map<std::string, int64_t> subnet_bans_;
    std::map<std::string, std::deque<int64_t>> device_failures_;
    std::map<std::string, int64_t> device_bans_;
};

struct ConnSlot {
    SecurityGuard* guard = nullptr;
    std::string ip;
    bool released = false;

    void release() {
        if (!released && guard) {
            released = true;
            guard->release_connection(ip);
        }
    }
    ~ConnSlot() { release(); }
};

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
int recv_line_timeout(int fd, std::string& out_line, int timeout_ms, size_t max_len = 8192) {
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
    std::shared_ptr<ConnSlot> responder_slot;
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
        std::printf("[%s] [+] Registered %s (%s, %s) from %s\n",
                    now_timestamp().c_str(),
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
            std::printf("[%s] [-] Disconnected %s (%s)\n",
                        now_timestamp().c_str(),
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
        std::shared_ptr<ConnSlot> resp_slot;
        {
            std::unique_lock<std::mutex> lk(pt->mu);
            pt->cv.wait_for(lk, std::chrono::seconds(12), [&]() {
                return pt->matched || pt->cancelled || !g_running.load();
            });
            if (pt->matched && pt->responder_fd >= 0) {
                resp_fd = pt->responder_fd;
                resp_slot = pt->responder_slot;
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

        splice_bidirectional(init_fd, resp_fd, g_sec_cfg.tunnel_idle_sec);
        ::close(init_fd);
        ::close(resp_fd);
        /* resp_slot releases automatically on scope exit */
    }

    void handle_tunnel_accept(
        int resp_fd,
        std::shared_ptr<ConnSlot> resp_slot,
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
            pt->responder_slot = std::move(resp_slot);
            pt->matched = true;
        }
        pt->cv.notify_one();
    }

private:
    void remove_tunnel(const std::string& tunnel_id) {
        std::lock_guard<std::mutex> lock(mu_);
        tunnels_.erase(tunnel_id);
    }

    static void splice_bidirectional(int fd_a, int fd_b, int idle_timeout_sec) {
        std::vector<uint8_t> buf(65536);
        struct pollfd pfds[2]{};
        pfds[0].fd = fd_a;
        pfds[0].events = POLLIN;
        pfds[1].fd = fd_b;
        pfds[1].events = POLLIN;
        auto last_active = std::chrono::steady_clock::now();

        while (g_running.load()) {
            int pr = ::poll(pfds, 2, 1000);
            if (pr == 0) {
                if (idle_timeout_sec > 0 &&
                    std::chrono::steady_clock::now() - last_active > std::chrono::seconds(idle_timeout_sec)) {
                    return;
                }
                continue;
            }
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
                    last_active = std::chrono::steady_clock::now();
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

void tarpit_sleep() {
    if (g_sec_cfg.auth_fail_tarpit_ms > 0) {
        std::this_thread::sleep_for(std::chrono::milliseconds(g_sec_cfg.auth_fail_tarpit_ms));
    }
}

void handle_connection(RelayServer* server, SecurityGuard* security, int fd, std::string remote_ip, std::shared_ptr<ConnSlot> slot) {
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
    int rrc = recv_line_timeout(fd, first_line, g_sec_cfg.handshake_timeout_ms);
    if (rrc != 1) {
        if (rrc == 0) {
            security->record_failure(remote_ip, "", "handshake_timeout");
        }
        ::close(fd);
        return;
    }

    auto f = lanhub::json::parse_flat_object(first_line);
    std::string type = f["type"];
    std::string room = f["room"].empty() ? "default" : f["room"];
    std::string auth = f["auth"];

    if (type == "relay_register") {
        std::string dev_id = f["device_id"];
        if (security->is_device_banned(dev_id)) {
            tarpit_sleep();
            ::close(fd);
            return;
        }
        if (dev_id.empty() || !verify_auth(nonce, dev_id, auth)) {
            security->record_failure(remote_ip, dev_id, "invalid_token");
            send_line(fd, "{\"type\":\"relay_error\",\"error\":\"invalid_token\"}");
            tarpit_sleep();
            ::close(fd);
            return;
        }
        security->record_auth_success(remote_ip, dev_id);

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
        if (security->is_device_banned(from_id)) {
            tarpit_sleep();
            ::close(fd);
            return;
        }
        if (tid.empty() || from_id.empty() || to_id.empty() || !verify_auth(nonce, tid, auth)) {
            security->record_failure(remote_ip, from_id, "invalid_tunnel_auth");
            send_line(fd, "{\"type\":\"relay_error\",\"error\":\"invalid_token\"}");
            tarpit_sleep();
            ::close(fd);
            return;
        }
        security->record_auth_success(remote_ip, from_id);
        server->handle_tunnel_open(fd, tid, from_id, to_id, room);
        return;
    }

    if (type == "relay_accept") {
        std::string tid = f["tunnel_id"];
        std::string dev_id = f["device_id"];
        if (security->is_device_banned(dev_id)) {
            tarpit_sleep();
            ::close(fd);
            return;
        }
        if (tid.empty() || dev_id.empty() || !verify_auth(nonce, tid, auth)) {
            security->record_failure(remote_ip, dev_id, "invalid_accept_auth");
            send_line(fd, "{\"type\":\"relay_error\",\"error\":\"invalid_token\"}");
            tarpit_sleep();
            ::close(fd);
            return;
        }
        security->record_auth_success(remote_ip, dev_id);
        server->handle_tunnel_accept(fd, std::move(slot), tid, dev_id, room);
        return;
    }

    /* Unrecognized / scanner garbage packet (e.g. HTTP/SSH probe) */
    security->record_failure(remote_ip, "", "malformed_probe");
    tarpit_sleep();
    ::close(fd);
}

void print_usage(const char* prog) {
    std::printf(
        "Usage: %s --token SECRET [OPTIONS]\n\n"
        "LanHub Zero-Trust Encrypted Relay Server (Hardened)\n"
        "  --bind <ip>             Bind IPv4 address (default: 0.0.0.0)\n"
        "  --port <port>           Listening TCP port (default: 53320; tip: use a random high port)\n"
        "  --token <secret>        Required access secret (HMAC-SHA256 verified, >=12 chars recommended)\n"
        "  --allow-no-token        Explicitly allow running without a global token (NOT recommended on public servers)\n"
        "  --ban-threshold <N>     Failures within 5 min before IP/device ban (default: 5)\n"
        "  --ban-minutes <M>       Initial ban duration in minutes; escalates 1x -> 6x -> 24h (default: 30)\n"
        "  --ban-file <path>       Optional persistent banlist file (survives restarts)\n"
        "  --max-conns <N>         Global max concurrent connections (default: 256)\n"
        "  --max-ip-conns <N>      Max concurrent connections per IP (default: 16)\n"
        "  --max-conn-rate <N>     Max new connections per second per IP (default: 10)\n",
        prog
    );
}

#ifdef LANHUB_RELAY_SELF_TEST
int run_security_self_test() {
    SecurityConfig cfg;
    cfg.ban_threshold = 3;
    cfg.ban_minutes = 30;
    cfg.subnet_ban_distinct_ips = 3;
    cfg.max_ip_conns = 2;
    cfg.max_ip_rate_per_sec = 5;
    cfg.ban_file = "/tmp/lanhub_relay_test_banlist.txt";
    std::remove(cfg.ban_file.c_str());

    SecurityGuard guard(cfg);
    std::string reason;

    /* 1. Normal acquire/release & per-IP concurrency cap */
    if (!guard.allow_and_acquire("10.0.0.1", reason)) return 1;
    if (!guard.allow_and_acquire("10.0.0.1", reason)) return 2;
    if (guard.allow_and_acquire("10.0.0.1", reason) || reason != "max_ip_conns") return 3;
    guard.release_connection("10.0.0.1");
    guard.release_connection("10.0.0.1");

    /* 2. Auth failures -> IP ban */
    guard.record_failure("203.0.113.10", "dev-bad", "invalid_token");
    guard.record_failure("203.0.113.10", "dev-bad", "invalid_token");
    if (!guard.allow_and_acquire("203.0.113.10", reason)) return 4;
    guard.release_connection("203.0.113.10");
    guard.record_failure("203.0.113.10", "dev-bad", "invalid_token");
    if (guard.allow_and_acquire("203.0.113.10", reason) || reason != "banned_ip") return 5;
    if (!guard.is_device_banned("dev-bad")) return 6;

    /* 3. /24 subnet escalation after 3 distinct banned IPs in 203.0.113.0/24 */
    for (int i = 0; i < 3; ++i) guard.record_failure("203.0.113.11", "", "invalid_token");
    for (int i = 0; i < 3; ++i) guard.record_failure("203.0.113.12", "", "invalid_token");
    if (guard.allow_and_acquire("203.0.113.99", reason) || reason != "banned_subnet") return 7;

    /* 4. Persistent banlist reload */
    SecurityGuard guard2(cfg);
    if (guard2.allow_and_acquire("203.0.113.10", reason) || reason != "banned_ip") return 8;
    if (guard2.allow_and_acquire("203.0.113.88", reason) || reason != "banned_subnet") return 9;
    std::remove(cfg.ban_file.c_str());

    std::printf("[PASS] lanhub_relay SecurityGuard tests (IP ban, device ban, /24 subnet ban, conn caps, persistence)\n");
    return 0;
}
#endif

} // namespace

int main(int argc, char** argv) {
#ifdef LANHUB_RELAY_SELF_TEST
    (void)argc;
    (void)argv;
    return run_security_self_test();
#endif

    std::string bind_addr = "0.0.0.0";
    uint16_t port = 53320;
    bool allow_no_token = false;

    for (int i = 1; i < argc; ++i) {
        std::string arg = argv[i];
        if ((arg == "--port" || arg == "-p") && i + 1 < argc) {
            port = static_cast<uint16_t>(std::stoi(argv[++i]));
        } else if ((arg == "--bind" || arg == "-b") && i + 1 < argc) {
            bind_addr = argv[++i];
        } else if ((arg == "--token" || arg == "-t") && i + 1 < argc) {
            g_server_token = argv[++i];
        } else if (arg == "--allow-no-token") {
            allow_no_token = true;
        } else if (arg == "--ban-threshold" && i + 1 < argc) {
            g_sec_cfg.ban_threshold = std::max(1, std::stoi(argv[++i]));
        } else if (arg == "--ban-minutes" && i + 1 < argc) {
            g_sec_cfg.ban_minutes = std::max(1, std::stoi(argv[++i]));
        } else if (arg == "--ban-file" && i + 1 < argc) {
            g_sec_cfg.ban_file = argv[++i];
        } else if (arg == "--max-conns" && i + 1 < argc) {
            g_sec_cfg.max_total_conns = std::max(8, std::stoi(argv[++i]));
        } else if (arg == "--max-ip-conns" && i + 1 < argc) {
            g_sec_cfg.max_ip_conns = std::max(2, std::stoi(argv[++i]));
        } else if (arg == "--max-conn-rate" && i + 1 < argc) {
            g_sec_cfg.max_ip_rate_per_sec = std::max(2, std::stoi(argv[++i]));
        } else if (arg == "--help" || arg == "-h") {
            print_usage(argv[0]);
            return 0;
        }
    }

    if (g_server_token.empty() && !allow_no_token) {
        std::fprintf(stderr,
                     "Error: --token is required for security on public servers.\n"
                     "Example: %s --port 41927 --token 'YourStrongRandomSecret123!'\n"
                     "(Pass --allow-no-token only if running inside a trusted private network.)\n",
                     argv[0]);
        return 2;
    }
    if (!g_server_token.empty() && g_server_token.size() < 12) {
        std::fprintf(stderr, "[WARN] --token is shorter than 12 characters; consider using a stronger secret.\n");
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

    SecurityGuard security(g_sec_cfg);
    RelayServer server;

    std::printf("[%s] LanHub Relay Server listening on %s:%u (auth=%s, ban=%d fails -> %dm+, max_conns=%d, max_ip=%d, rate=%d/s)\n",
                now_timestamp().c_str(),
                bind_addr.c_str(),
                static_cast<unsigned>(port),
                g_server_token.empty() ? "NO_TOKEN" : "HMAC-SHA256",
                g_sec_cfg.ban_threshold,
                g_sec_cfg.ban_minutes,
                g_sec_cfg.max_total_conns,
                g_sec_cfg.max_ip_conns,
                g_sec_cfg.max_ip_rate_per_sec);
    std::fflush(stdout);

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

        std::string reject_reason;
        if (!security.allow_and_acquire(remote_ip, reject_reason)) {
            if (reject_reason == "rate_limit" || reject_reason == "max_ip_conns") {
                std::printf("[%s] [RATE_LIMIT] ip=%s reason=%s\n",
                            now_timestamp().c_str(), remote_ip.c_str(), reject_reason.c_str());
                std::fflush(stdout);
            }
            ::close(client_fd);
            continue;
        }

        auto slot = std::make_shared<ConnSlot>();
        slot->guard = &security;
        slot->ip = remote_ip;

        std::thread([&server, &security, client_fd, remote_ip, slot]() mutable {
            handle_connection(&server, &security, client_fd, remote_ip, std::move(slot));
        }).detach();
    }

    ::close(listen_fd);
    std::printf("[%s] LanHub Relay Server stopped.\n", now_timestamp().c_str());
    return 0;
}
