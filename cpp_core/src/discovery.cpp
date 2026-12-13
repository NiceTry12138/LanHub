#include "discovery.hpp"
#include "json_util.hpp"

#include <chrono>
#include <cstring>
#include <string>

#if defined(_WIN32)
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <cerrno>
#include <ifaddrs.h>
#include <net/if.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>
#endif

namespace lanhub {

namespace {

constexpr const char* kMulticastGroup = "239.255.77.77";
constexpr const char* kBroadcastAddr = "255.255.255.255";

std::string build_beacon_json(const DiscoveryIdentity& id, const std::string& type) {
    std::string out;
    out.reserve(256);
    out.append("{\"proto\":\"lanhub\",\"ver\":1,\"type\":");
    out.append(json::quote(type));
    out.append(",\"id\":");
    out.append(json::quote(id.device_id));
    out.append(",\"name\":");
    out.append(json::quote(id.device_name));
    out.append(",\"os\":");
    out.append(json::quote(id.os_name));
    out.append(",\"port\":");
    out.append(std::to_string(id.service_port));
    out.append(",\"fp\":");
    out.append(json::quote(id.fp_short));
    out.push_back('}');
    return out;
}

} // namespace

DiscoveryService::DiscoveryService(
    DiscoveryIdentity identity,
    uint16_t discovery_port,
    BeaconHandler on_beacon,
    LogHandler on_log
)
    : identity_(std::move(identity)),
      discovery_port_(discovery_port == 0 ? 53318 : discovery_port),
      on_beacon_(std::move(on_beacon)),
      on_log_(std::move(on_log)) {}

DiscoveryService::~DiscoveryService() {
    stop();
}

bool DiscoveryService::start() {
    if (running_.exchange(true)) {
        return true;
    }

#if defined(_WIN32)
    WSADATA wsa_data{};
    WSAStartup(MAKEWORD(2, 2), &wsa_data);
#endif

    int fd = static_cast<int>(::socket(AF_INET, SOCK_DGRAM, 0));
    if (fd < 0) {
        running_.store(false);
        if (on_log_) {
            on_log_("error", "Failed to create discovery UDP socket");
        }
        return false;
    }

    int yes = 1;
    ::setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&yes), sizeof(yes));
#if defined(SO_REUSEPORT)
    ::setsockopt(fd, SOL_SOCKET, SO_REUSEPORT, reinterpret_cast<const char*>(&yes), sizeof(yes));
#endif
    ::setsockopt(fd, SOL_SOCKET, SO_BROADCAST, reinterpret_cast<const char*>(&yes), sizeof(yes));

    unsigned char loop = 1;
    ::setsockopt(fd, IPPROTO_IP, IP_MULTICAST_LOOP, reinterpret_cast<const char*>(&loop), sizeof(loop));

    unsigned char ttl = 2;
    ::setsockopt(fd, IPPROTO_IP, IP_MULTICAST_TTL, reinterpret_cast<const char*>(&ttl), sizeof(ttl));

#if defined(_WIN32)
    DWORD timeout_ms = 250;
    ::setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&timeout_ms), sizeof(timeout_ms));
#else
    struct timeval tv{};
    tv.tv_sec = 0;
    tv.tv_usec = 250000;
    ::setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
#endif

    sockaddr_in bind_addr{};
    bind_addr.sin_family = AF_INET;
    bind_addr.sin_addr.s_addr = htonl(INADDR_ANY);
    bind_addr.sin_port = htons(discovery_port_);

    if (::bind(fd, reinterpret_cast<sockaddr*>(&bind_addr), sizeof(bind_addr)) < 0) {
        if (on_log_) {
            on_log_("error", "Failed to bind discovery UDP port " + std::to_string(discovery_port_));
        }
#if defined(_WIN32)
        ::closesocket(fd);
#else
        ::close(fd);
#endif
        running_.store(false);
        return false;
    }

    ip_mreq mreq{};
    ::inet_pton(AF_INET, kMulticastGroup, &mreq.imr_multiaddr);
    mreq.imr_interface.s_addr = htonl(INADDR_ANY);
    if (::setsockopt(fd, IPPROTO_IP, IP_ADD_MEMBERSHIP, reinterpret_cast<const char*>(&mreq), sizeof(mreq)) < 0) {
        if (on_log_) {
            on_log_("warn", "Multicast group join skipped; falling back to broadcast/loopback");
        }
    }

    sock_fd_ = fd;
    if (on_log_) {
        on_log_("info", "Discovery started on UDP port " + std::to_string(discovery_port_));
    }

    recv_thread_ = std::thread(&DiscoveryService::recv_loop, this);
    announce_thread_ = std::thread(&DiscoveryService::announce_loop, this);

    send_probe();
    return true;
}

void DiscoveryService::stop() {
    if (!running_.exchange(false)) {
        return;
    }

    send_packet("bye");
    send_packet("bye");

    if (announce_thread_.joinable()) {
        announce_thread_.join();
    }
    if (recv_thread_.joinable()) {
        recv_thread_.join();
    }
    close_socket();

    if (on_log_) {
        on_log_("info", "Discovery stopped");
    }
}

void DiscoveryService::send_probe() {
    if (!running_.load()) {
        return;
    }
    send_packet("probe");
}

void DiscoveryService::close_socket() {
    std::lock_guard<std::mutex> lock(send_mutex_);
    if (sock_fd_ >= 0) {
#if defined(_WIN32)
        ::closesocket(sock_fd_);
#else
        ::close(sock_fd_);
#endif
        sock_fd_ = -1;
    }
}

void DiscoveryService::send_to_addr(const std::string& payload, const char* ipv4, uint16_t port) {
    sockaddr_in dst{};
    dst.sin_family = AF_INET;
    dst.sin_port = htons(port);
    if (::inet_pton(AF_INET, ipv4, &dst.sin_addr) != 1) {
        return;
    }
    ::sendto(
        sock_fd_,
        payload.data(),
#if defined(_WIN32)
        static_cast<int>(payload.size()),
#else
        payload.size(),
#endif
        0,
        reinterpret_cast<const sockaddr*>(&dst),
        sizeof(dst)
    );
}

void DiscoveryService::send_packet(const std::string& type) {
    std::lock_guard<std::mutex> lock(send_mutex_);
    if (sock_fd_ < 0) {
        return;
    }
    const std::string payload = build_beacon_json(identity_, type);
    send_to_addr(payload, kMulticastGroup, discovery_port_);
    send_to_addr(payload, kBroadcastAddr, discovery_port_);

#if !defined(_WIN32)
    /* Also send to each active non-loopback IPv4 interface's directed subnet broadcast
       (e.g. 192.168.1.255) so macOS/Android discovery works reliably even with VPN tunnels active. */
    struct ifaddrs* ifaddr = nullptr;
    if (::getifaddrs(&ifaddr) == 0 && ifaddr != nullptr) {
        for (struct ifaddrs* ifa = ifaddr; ifa != nullptr; ifa = ifa->ifa_next) {
            if (ifa->ifa_addr == nullptr || ifa->ifa_addr->sa_family != AF_INET) {
                continue;
            }
            if ((ifa->ifa_flags & IFF_UP) == 0 || (ifa->ifa_flags & IFF_LOOPBACK) != 0) {
                continue;
            }
            if ((ifa->ifa_flags & IFF_BROADCAST) != 0 && ifa->ifa_broadaddr != nullptr &&
                ifa->ifa_broadaddr->sa_family == AF_INET) {
                auto* bcast = reinterpret_cast<sockaddr_in*>(ifa->ifa_broadaddr);
                char bcast_ip[INET_ADDRSTRLEN]{};
                if (::inet_ntop(AF_INET, &bcast->sin_addr, bcast_ip, sizeof(bcast_ip)) != nullptr) {
                    send_to_addr(payload, bcast_ip, discovery_port_);
                }
            }
        }
        ::freeifaddrs(ifaddr);
    }
#endif
}

void DiscoveryService::announce_loop() {
    using namespace std::chrono_literals;
    int ticks = 0;
    send_packet("hello");
    while (running_.load()) {
        std::this_thread::sleep_for(200ms);
        if (!running_.load()) {
            break;
        }
        if (++ticks >= 10) { /* every 2 seconds */
            ticks = 0;
            send_packet("hello");
        }
    }
}

void DiscoveryService::recv_loop() {
    char buf[2048]{};
    while (running_.load()) {
        sockaddr_in src{};
#if defined(_WIN32)
        int src_len = sizeof(src);
        int n = ::recvfrom(sock_fd_, buf, sizeof(buf) - 1, 0, reinterpret_cast<sockaddr*>(&src), &src_len);
#else
        socklen_t src_len = sizeof(src);
        ssize_t n = ::recvfrom(sock_fd_, buf, sizeof(buf) - 1, 0, reinterpret_cast<sockaddr*>(&src), &src_len);
#endif
        if (n <= 0) {
            continue;
        }
        buf[n] = '\0';

        auto fields = json::parse_flat_object(std::string_view(buf, static_cast<size_t>(n)));
        auto proto_it = fields.find("proto");
        if (proto_it == fields.end() || proto_it->second != "lanhub") {
            continue;
        }

        auto id_it = fields.find("id");
        if (id_it == fields.end() || id_it->second.empty() || id_it->second == identity_.device_id) {
            continue;
        }

        char ip_buf[INET_ADDRSTRLEN]{};
        ::inet_ntop(AF_INET, &src.sin_addr, ip_buf, sizeof(ip_buf));

        DiscoveredBeacon beacon;
        beacon.device_id = id_it->second;
        beacon.ip_address = ip_buf;
        if (auto it = fields.find("type"); it != fields.end()) beacon.type = it->second;
        if (auto it = fields.find("name"); it != fields.end()) beacon.device_name = it->second;
        if (auto it = fields.find("os"); it != fields.end()) beacon.os_name = it->second;
        if (auto it = fields.find("fp"); it != fields.end()) beacon.fp_short = it->second;
        if (auto it = fields.find("port"); it != fields.end()) {
            try {
                beacon.service_port = static_cast<uint16_t>(std::stoul(it->second));
            } catch (...) {
                beacon.service_port = 53317;
            }
        }

        if (beacon.type == "probe") {
            send_packet("hello");
        }

        if (on_beacon_) {
            on_beacon_(beacon);
        }
    }
}

} // namespace lanhub
