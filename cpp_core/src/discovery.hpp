#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <thread>

namespace lanhub {

struct DiscoveredBeacon {
    std::string type;       /* "hello", "probe", "bye" */
    std::string device_id;
    std::string device_name;
    std::string os_name;
    std::string ip_address;
    uint16_t service_port = 0;
    std::string fp_short;
};

struct DiscoveryIdentity {
    std::string device_id;
    std::string device_name;
    std::string os_name;
    uint16_t service_port = 53317;
    std::string fp_short;
};

class DiscoveryService {
public:
    using BeaconHandler = std::function<void(const DiscoveredBeacon&)>;
    using LogHandler = std::function<void(const std::string& level, const std::string& msg)>;

    DiscoveryService(
        DiscoveryIdentity identity,
        uint16_t discovery_port,
        BeaconHandler on_beacon,
        LogHandler on_log
    );
    ~DiscoveryService();

    DiscoveryService(const DiscoveryService&) = delete;
    DiscoveryService& operator=(const DiscoveryService&) = delete;

    bool start();
    void stop();
    void send_probe();

private:
    void recv_loop();
    void announce_loop();
    void send_packet(const std::string& type);
    void send_to_addr(const std::string& payload, const char* ipv4, uint16_t port);
    void close_socket();

    DiscoveryIdentity identity_;
    uint16_t discovery_port_;
    BeaconHandler on_beacon_;
    LogHandler on_log_;

    std::atomic<bool> running_{false};
    int sock_fd_ = -1;
    std::mutex send_mutex_;
    std::thread recv_thread_;
    std::thread announce_thread_;
};

} // namespace lanhub
