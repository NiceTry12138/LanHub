#pragma once

#include "discovery.hpp"
#include "lanhub/lanhub.h"

#include <atomic>
#include <chrono>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

namespace lanhub {

struct PeerInfo {
    std::string device_id;
    std::string device_name;
    std::string os_name;
    std::string ip_address;
    uint16_t service_port = 53317;
    std::string fp_short;
    bool paired = false;
    int32_t battery_pct = -1;
    bool is_charging = false;
    uint64_t net_rx_bps = 0;
    uint64_t net_tx_bps = 0;
    int32_t unread_notifications = -1;
    std::chrono::steady_clock::time_point last_seen;
};

class LanhubEngine {
public:
    explicit LanhubEngine(const LanhubConfig& cfg);
    ~LanhubEngine();

    LanhubEngine(const LanhubEngine&) = delete;
    LanhubEngine& operator=(const LanhubEngine&) = delete;

    bool start();
    void stop();

    void set_event_callback(LanhubEventCallback cb, void* user_data);
    void trigger_scan();
    void update_local_status(const LanhubLocalStatus& status);

    const std::string& device_id() const { return identity_.device_id; }
    const std::string& fp_short() const { return identity_.fp_short; }
    std::string get_peers_json() const;

private:
    static std::string os_type_to_string(LanhubOsType os);
    std::string load_or_create_device_id(const std::string& requested_id, const std::string& data_dir);

    void on_beacon(const DiscoveredBeacon& beacon);
    void prune_loop();
    void emit_event(LanhubEventType type, const std::string& json_payload);
    void emit_log(const std::string& level, const std::string& message);
    void emit_peers_changed();
    std::string serialize_peers_locked() const;

    DiscoveryIdentity identity_;
    std::string data_dir_;
    uint16_t discovery_port_ = 53318;

    mutable std::mutex callback_mutex_;
    LanhubEventCallback callback_ = nullptr;
    void* callback_user_data_ = nullptr;

    mutable std::mutex state_mutex_;
    LanhubLocalStatus local_status_{-1, 0, 0, 0, -1};
    std::map<std::string, PeerInfo> peers_;

    std::atomic<bool> running_{false};
    std::unique_ptr<DiscoveryService> discovery_;
    std::thread prune_thread_;
};

} // namespace lanhub
