#include "engine.hpp"
#include "crypto.hpp"
#include "json_util.hpp"

#include <chrono>
#include <filesystem>
#include <fstream>

namespace lanhub {

namespace {

constexpr auto kPeerTimeout = std::chrono::seconds(8);

std::string trim(const std::string& s) {
    size_t start = s.find_first_not_of(" \r\n\t");
    if (start == std::string::npos) return {};
    size_t end = s.find_last_not_of(" \r\n\t");
    return s.substr(start, end - start + 1);
}

} // namespace

LanhubEngine::LanhubEngine(const LanhubConfig& cfg) {
    data_dir_ = cfg.data_dir ? cfg.data_dir : "";
    std::string req_id = cfg.device_id ? cfg.device_id : "";

    identity_.device_id = load_or_create_device_id(req_id, data_dir_);
    identity_.device_name = (cfg.device_name && cfg.device_name[0] != '\0') ? cfg.device_name : "LanHub Device";
    identity_.os_name = os_type_to_string(cfg.os_type);
    identity_.service_port = cfg.service_port == 0 ? 53317 : cfg.service_port;
    /* Placeholder deterministic short fingerprint until M2 mbedTLS X.509 cert is generated */
    identity_.fp_short = crypto::to_hex(crypto::sha256(identity_.device_id)).substr(0, 12);
    discovery_port_ = cfg.discovery_port == 0 ? 53318 : cfg.discovery_port;
}

LanhubEngine::~LanhubEngine() {
    stop();
}

std::string LanhubEngine::os_type_to_string(LanhubOsType os) {
    switch (os) {
        case LANHUB_OS_MACOS: return "macos";
        case LANHUB_OS_ANDROID: return "android";
        case LANHUB_OS_IOS: return "ios";
        case LANHUB_OS_WINDOWS: return "windows";
        case LANHUB_OS_LINUX: return "linux";
        default: return "unknown";
    }
}

std::string LanhubEngine::load_or_create_device_id(const std::string& requested_id, const std::string& data_dir) {
    if (!requested_id.empty()) {
        return requested_id;
    }

    if (!data_dir.empty()) {
        try {
            std::filesystem::path dir(data_dir);
            std::filesystem::create_directories(dir);
            std::filesystem::path id_file = dir / "device_id.txt";
            if (std::filesystem::exists(id_file)) {
                std::ifstream in(id_file);
                std::string existing;
                std::getline(in, existing);
                existing = trim(existing);
                if (!existing.empty()) {
                    return existing;
                }
            }
            std::string generated = crypto::generate_uuid_v4();
            std::ofstream out(id_file, std::ios::trunc);
            if (out.is_open()) {
                out << generated << "\n";
            }
            return generated;
        } catch (...) {
            /* Fall back to ephemeral UUID if filesystem is unavailable */
        }
    }
    return crypto::generate_uuid_v4();
}

bool LanhubEngine::start() {
    if (running_.exchange(true)) {
        return true;
    }

    emit_log("info", "Starting LanHub engine (" + identity_.device_name + " / " + identity_.device_id.substr(0, 8) + ")");

    discovery_ = std::make_unique<DiscoveryService>(
        identity_,
        discovery_port_,
        [this](const DiscoveredBeacon& b) { on_beacon(b); },
        [this](const std::string& level, const std::string& msg) { emit_log(level, msg); }
    );

    if (!discovery_->start()) {
        discovery_.reset();
        running_.store(false);
        return false;
    }

    prune_thread_ = std::thread(&LanhubEngine::prune_loop, this);
    return true;
}

void LanhubEngine::stop() {
    if (!running_.exchange(false)) {
        return;
    }

    if (discovery_) {
        discovery_->stop();
        discovery_.reset();
    }
    if (prune_thread_.joinable()) {
        prune_thread_.join();
    }

    {
        std::lock_guard<std::mutex> lock(state_mutex_);
        peers_.clear();
    }
    emit_peers_changed();
    emit_log("info", "LanHub engine stopped");
}

void LanhubEngine::set_event_callback(LanhubEventCallback cb, void* user_data) {
    std::lock_guard<std::mutex> lock(callback_mutex_);
    callback_ = cb;
    callback_user_data_ = user_data;
}

void LanhubEngine::trigger_scan() {
    if (discovery_) {
        emit_log("info", "Sending LAN discovery probe");
        discovery_->send_probe();
    }
}

void LanhubEngine::update_local_status(const LanhubLocalStatus& status) {
    std::lock_guard<std::mutex> lock(state_mutex_);
    local_status_ = status;
}

std::string LanhubEngine::get_peers_json() const {
    std::lock_guard<std::mutex> lock(state_mutex_);
    return serialize_peers_locked();
}

void LanhubEngine::on_beacon(const DiscoveredBeacon& beacon) {
    bool changed = false;
    std::string log_msg;

    {
        std::lock_guard<std::mutex> lock(state_mutex_);
        if (beacon.type == "bye") {
            auto it = peers_.find(beacon.device_id);
            if (it != peers_.end()) {
                log_msg = "Peer went offline: " + it->second.device_name + " (" + it->second.ip_address + ")";
                peers_.erase(it);
                changed = true;
            }
        } else {
            auto now = std::chrono::steady_clock::now();
            auto it = peers_.find(beacon.device_id);
            if (it == peers_.end()) {
                PeerInfo info;
                info.device_id = beacon.device_id;
                info.device_name = beacon.device_name.empty() ? "Unknown Device" : beacon.device_name;
                info.os_name = beacon.os_name.empty() ? "unknown" : beacon.os_name;
                info.ip_address = beacon.ip_address;
                info.service_port = beacon.service_port;
                info.fp_short = beacon.fp_short;
                info.last_seen = now;
                log_msg = "Discovered peer: " + info.device_name + " [" + info.os_name + "] @ " + info.ip_address;
                peers_.emplace(beacon.device_id, std::move(info));
                changed = true;
            } else {
                PeerInfo& info = it->second;
                info.last_seen = now;
                if (info.ip_address != beacon.ip_address ||
                    info.service_port != beacon.service_port ||
                    info.device_name != beacon.device_name ||
                    info.fp_short != beacon.fp_short) {
                    info.ip_address = beacon.ip_address;
                    info.service_port = beacon.service_port;
                    if (!beacon.device_name.empty()) info.device_name = beacon.device_name;
                    if (!beacon.fp_short.empty()) info.fp_short = beacon.fp_short;
                    changed = true;
                }
            }
        }
    }

    if (!log_msg.empty()) {
        emit_log("info", log_msg);
    }
    if (changed) {
        emit_peers_changed();
    }
}

void LanhubEngine::prune_loop() {
    using namespace std::chrono_literals;
    while (running_.load()) {
        std::this_thread::sleep_for(500ms);
        if (!running_.load()) {
            break;
        }
        bool changed = false;
        auto now = std::chrono::steady_clock::now();
        {
            std::lock_guard<std::mutex> lock(state_mutex_);
            for (auto it = peers_.begin(); it != peers_.end();) {
                if (now - it->second.last_seen > kPeerTimeout) {
                    it = peers_.erase(it);
                    changed = true;
                } else {
                    ++it;
                }
            }
        }
        if (changed) {
            emit_log("info", "Pruned timed-out LAN peer");
            emit_peers_changed();
        }
    }
}

void LanhubEngine::emit_event(LanhubEventType type, const std::string& json_payload) {
    LanhubEventCallback cb = nullptr;
    void* ud = nullptr;
    {
        std::lock_guard<std::mutex> lock(callback_mutex_);
        cb = callback_;
        ud = callback_user_data_;
    }
    if (cb != nullptr) {
        cb(type, json_payload.c_str(), ud);
    }
}

void LanhubEngine::emit_log(const std::string& level, const std::string& message) {
    std::string payload;
    payload.reserve(message.size() + 64);
    payload.append("{\"level\":");
    payload.append(json::quote(level));
    payload.append(",\"message\":");
    payload.append(json::quote(message));
    payload.push_back('}');
    emit_event(LANHUB_EVENT_LOG, payload);
}

void LanhubEngine::emit_peers_changed() {
    std::string payload = get_peers_json();
    emit_event(LANHUB_EVENT_PEERS_CHANGED, payload);
}

std::string LanhubEngine::serialize_peers_locked() const {
    std::string out;
    out.reserve(peers_.size() * 200 + 32);
    out.append("{\"peers\":[");
    bool first = true;
    for (const auto& [id, p] : peers_) {
        if (!first) {
            out.push_back(',');
        }
        first = false;
        out.append("{\"device_id\":");
        out.append(json::quote(p.device_id));
        out.append(",\"device_name\":");
        out.append(json::quote(p.device_name));
        out.append(",\"os\":");
        out.append(json::quote(p.os_name));
        out.append(",\"ip\":");
        out.append(json::quote(p.ip_address));
        out.append(",\"port\":");
        out.append(std::to_string(p.service_port));
        out.append(",\"fp_short\":");
        out.append(json::quote(p.fp_short));
        out.append(",\"paired\":");
        out.append(p.paired ? "true" : "false");
        out.append(",\"battery_pct\":");
        out.append(std::to_string(p.battery_pct));
        out.append(",\"is_charging\":");
        out.append(p.is_charging ? "true" : "false");
        out.append(",\"net_rx_bps\":");
        out.append(std::to_string(p.net_rx_bps));
        out.append(",\"net_tx_bps\":");
        out.append(std::to_string(p.net_tx_bps));
        out.append(",\"unread_notifications\":");
        out.append(std::to_string(p.unread_notifications));
        out.push_back('}');
    }
    out.append("]}");
    return out;
}

} // namespace lanhub
