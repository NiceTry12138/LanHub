#include "engine.hpp"
#include "json_util.hpp"

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <sstream>

namespace lanhub {

namespace {

constexpr auto kPeerTimeout = std::chrono::seconds(10);
constexpr size_t kChunkSize = 128 * 1024;

std::string trim(const std::string& s) {
    size_t start = s.find_first_not_of(" \r\n\t");
    if (start == std::string::npos) return {};
    size_t end = s.find_last_not_of(" \r\n\t");
    return s.substr(start, end - start + 1);
}

int64_t parse_i64(const std::unordered_map<std::string, std::string>& m, const std::string& key, int64_t fallback) {
    auto it = m.find(key);
    if (it == m.end() || it->second.empty()) return fallback;
    try {
        return std::stoll(it->second);
    } catch (...) {
        return fallback;
    }
}

uint64_t parse_u64(const std::unordered_map<std::string, std::string>& m, const std::string& key, uint64_t fallback) {
    auto it = m.find(key);
    if (it == m.end() || it->second.empty()) return fallback;
    try {
        return std::stoull(it->second);
    } catch (...) {
        return fallback;
    }
}

std::vector<std::string> split_json_objects_array(const std::string& json_str, const std::string& array_key) {
    std::vector<std::string> out;
    std::string needle = "\"" + array_key + "\":";
    size_t pos = json_str.find(needle);
    if (pos == std::string::npos) return out;
    size_t lb = json_str.find('[', pos + needle.size());
    if (lb == std::string::npos) return out;
    bool in_str = false;
    bool esc = false;
    int depth = 0;
    size_t obj_start = std::string::npos;
    for (size_t i = lb + 1; i < json_str.size(); ++i) {
        char c = json_str[i];
        if (esc) { esc = false; continue; }
        if (c == '\\' && in_str) { esc = true; continue; }
        if (c == '\"') { in_str = !in_str; continue; }
        if (in_str) continue;
        if (c == ']' && depth == 0) break;
        if (c == '{') {
            if (depth == 0) obj_start = i;
            ++depth;
        } else if (c == '}') {
            --depth;
            if (depth == 0 && obj_start != std::string::npos) {
                out.push_back(json_str.substr(obj_start, i - obj_start + 1));
                obj_start = std::string::npos;
            }
        }
    }
    return out;
}

std::string relay_room_id(const std::string& token) {
    if (token.empty()) return "default";
    return crypto::to_hex(crypto::sha256("lanhub-room:" + token));
}

std::string relay_auth_mac(const std::string& token, const std::string& nonce, const std::string& subject_id) {
    if (token.empty()) return "";
    return crypto::to_hex(crypto::hmac_sha256(token, nonce + "|" + subject_id));
}

} // namespace

LanhubEngine::LanhubEngine(const LanhubConfig& cfg) {
    data_dir_ = cfg.data_dir ? cfg.data_dir : "";
    std::string req_id = cfg.device_id ? cfg.device_id : "";

    identity_.device_id = load_or_create_device_id(req_id, data_dir_);
    identity_.device_name = (cfg.device_name && cfg.device_name[0] != '\0') ? cfg.device_name : "LanHub Device";
    identity_.os_name = os_type_to_string(cfg.os_type);
    identity_.service_port = cfg.service_port == 0 ? 53317 : cfg.service_port;
    discovery_port_ = cfg.discovery_port == 0 ? 53318 : cfg.discovery_port;

    load_or_create_identity_keys(data_dir_);
    identity_.fp_short = handshake_id_.fingerprint_hex.substr(0, 12);

    handshake_id_.device_id = identity_.device_id;
    handshake_id_.device_name = identity_.device_name;
    handshake_id_.os_name = identity_.os_name;

    load_trusted_peers();
    load_relay_config();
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
        case LANHUB_OS_HARMONYOS: return "harmonyos";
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
                if (!existing.empty()) return existing;
            }
            std::string generated = crypto::generate_uuid_v4();
            std::ofstream out(id_file, std::ios::trunc);
            if (out.is_open()) out << generated << "\n";
            return generated;
        } catch (...) {
        }
    }
    return crypto::generate_uuid_v4();
}

void LanhubEngine::load_or_create_identity_keys(const std::string& data_dir) {
    bool loaded = false;
    if (!data_dir.empty()) {
        try {
            std::filesystem::path dir(data_dir);
            std::filesystem::create_directories(dir);
            std::filesystem::path key_file = dir / "identity_x25519.hex";
            if (std::filesystem::exists(key_file)) {
                std::ifstream in(key_file);
                std::string hex;
                std::getline(in, hex);
                hex = trim(hex);
                if (crypto::from_hex_32(hex, handshake_id_.static_priv)) {
                    loaded = true;
                }
            }
            if (!loaded) {
                handshake_id_.static_priv = crypto::generate_x25519_private_key();
                std::ofstream out(key_file, std::ios::trunc);
                if (out.is_open()) {
                    out << crypto::to_hex(handshake_id_.static_priv.data(), 32) << "\n";
                }
                loaded = true;
            }
        } catch (...) {
        }
    }
    if (!loaded) {
        handshake_id_.static_priv = crypto::generate_x25519_private_key();
    }
    handshake_id_.static_pub = crypto::x25519_public_from_private(handshake_id_.static_priv);
    handshake_id_.fingerprint_hex = crypto::to_hex(crypto::sha256(handshake_id_.static_pub.data(), 32));
}

void LanhubEngine::load_trusted_peers() {
    if (data_dir_.empty()) return;
    try {
        std::filesystem::path path = std::filesystem::path(data_dir_) / "trusted_peers.tsv";
        if (!std::filesystem::exists(path)) return;
        std::ifstream in(path);
        std::string line;
        while (std::getline(in, line)) {
            line = trim(line);
            if (line.empty()) continue;
            std::vector<std::string> cols;
            std::stringstream ss(line);
            std::string item;
            while (std::getline(ss, item, '\t')) cols.push_back(item);
            if (cols.size() >= 2 && !cols[0].empty() && cols[1].size() == 64) {
                TrustedPeer tp;
                tp.device_id = cols[0];
                tp.fingerprint_hex = cols[1];
                tp.device_name = cols.size() > 2 ? cols[2] : "Peer";
                tp.os_name = cols.size() > 3 ? cols[3] : "unknown";
                trusted_peers_[tp.device_id] = std::move(tp);
            }
        }
    } catch (...) {
    }
}

void LanhubEngine::save_trusted_peers_locked() const {
    if (data_dir_.empty()) return;
    try {
        std::filesystem::path dir(data_dir_);
        std::filesystem::create_directories(dir);
        std::filesystem::path path = dir / "trusted_peers.tsv";
        std::ofstream out(path, std::ios::trunc);
        if (!out.is_open()) return;
        for (const auto& [id, tp] : trusted_peers_) {
            out << tp.device_id << '\t' << tp.fingerprint_hex << '\t'
                << tp.device_name << '\t' << tp.os_name << '\n';
        }
    } catch (...) {
    }
}

bool LanhubEngine::is_peer_trusted_locked(const std::string& peer_id, const std::string& fp_hex) const {
    auto it = trusted_peers_.find(peer_id);
    if (it == trusted_peers_.end()) return false;
    return crypto::constant_time_equal(it->second.fingerprint_hex, fp_hex);
}

bool LanhubEngine::start() {
    if (running_.exchange(true)) {
        return true;
    }

    uint16_t bound_port = identity_.service_port;
    listen_fd_ = tcp_listen_ipv4(identity_.service_port, bound_port);
    if (listen_fd_ < 0) {
        emit_log("error", "Failed to bind encrypted TCP port " + std::to_string(identity_.service_port));
        running_.store(false);
        return false;
    }
    identity_.service_port = bound_port;

    emit_log(
        "info",
        "Starting LanHub (" + identity_.device_name + " / TCP:" + std::to_string(bound_port) +
            " / FP:" + identity_.fp_short + ")"
    );

    accept_thread_ = std::thread(&LanhubEngine::accept_loop, this);

    discovery_ = std::make_unique<DiscoveryService>(
        identity_,
        discovery_port_,
        [this](const DiscoveredBeacon& b) { on_beacon(b); },
        [this](const std::string& level, const std::string& msg) { emit_log(level, msg); }
    );
    if (!discovery_->start()) {
        emit_log("warn", "UDP discovery failed to start; TCP server still active on port " + std::to_string(bound_port));
    }

    sync_thread_ = std::thread(&LanhubEngine::sync_and_prune_loop, this);
    relay_thread_ = std::thread(&LanhubEngine::relay_loop, this);
    emit_relay_status();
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

    if (listen_fd_ >= 0) {
        tcp_close_fd(listen_fd_);
        listen_fd_ = -1;
    }

    {
        std::lock_guard<std::mutex> lock(relay_mutex_);
        if (relay_ctrl_fd_ >= 0) {
            tcp_close_fd(relay_ctrl_fd_);
            relay_ctrl_fd_ = -1;
        }
        relay_connected_ = false;
    }

    std::vector<std::shared_ptr<PeerSession>> active_sessions;
    {
        std::lock_guard<std::mutex> lock(state_mutex_);
        for (auto& [id, s] : sessions_) {
            active_sessions.push_back(s);
        }
        sessions_.clear();
        responder_pairs_.clear();
        initiator_pairs_.clear();
        for (auto& [tid, tr] : incoming_transfers_) {
            if (tr && tr->file.is_open()) tr->file.close();
        }
        incoming_transfers_.clear();
    }
    for (auto& s : active_sessions) {
        if (s && s->channel) {
            s->channel->send_json("{\"type\":\"bye\"}");
            s->channel->close();
        }
    }

    if (accept_thread_.joinable()) accept_thread_.join();
    if (sync_thread_.joinable()) sync_thread_.join();
    if (relay_thread_.joinable()) relay_thread_.join();

    {
        std::vector<std::thread> to_join;
        {
            std::lock_guard<std::mutex> lock(worker_mutex_);
            to_join.swap(worker_threads_);
        }
        for (auto& t : to_join) {
            if (t.joinable()) t.join();
        }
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

void LanhubEngine::set_video_callback(LanhubVideoCallback cb, void* user_data) {
    std::lock_guard<std::mutex> lock(callback_mutex_);
    video_callback_ = cb;
    video_callback_user_data_ = user_data;
}

bool LanhubEngine::remote_request_start(
    const std::string& peer_device_id,
    int32_t max_fps,
    int32_t max_width,
    int32_t bitrate_kbps,
    uint8_t prefer_codec
) {
    std::shared_ptr<PeerSession> session;
    {
        std::lock_guard<std::mutex> lock(state_mutex_);
        auto it = sessions_.find(peer_device_id);
        if (it != sessions_.end() && it->second && it->second->active.load() && it->second->trusted.load()) {
            session = it->second;
        }
    }
    if (!session) return false;
    std::string msg;
    msg.append("{\"type\":\"remote_start\",\"max_fps\":");
    msg.append(std::to_string(max_fps > 0 ? max_fps : 25));
    msg.append(",\"max_width\":");
    msg.append(std::to_string(max_width > 0 ? max_width : 1280));
    msg.append(",\"bitrate_kbps\":");
    msg.append(std::to_string(bitrate_kbps > 0 ? bitrate_kbps : 3000));
    msg.append(",\"prefer_codec\":");
    msg.append(std::to_string(prefer_codec == LANHUB_CODEC_JPEG ? 2 : 1));
    msg.push_back('}');
    emit_log("info", "Requesting remote control start on " + session->peer_name);
    return session->channel->send_json(msg);
}

bool LanhubEngine::remote_request_stop(const std::string& peer_device_id) {
    std::shared_ptr<PeerSession> session;
    {
        std::lock_guard<std::mutex> lock(state_mutex_);
        auto it = sessions_.find(peer_device_id);
        if (it != sessions_.end() && it->second && it->second->active.load() && it->second->trusted.load()) {
            session = it->second;
        }
    }
    if (!session) return false;
    return session->channel->send_json("{\"type\":\"remote_stop\"}");
}

bool LanhubEngine::remote_request_keyframe(const std::string& peer_device_id) {
    std::shared_ptr<PeerSession> session;
    {
        std::lock_guard<std::mutex> lock(state_mutex_);
        auto it = sessions_.find(peer_device_id);
        if (it != sessions_.end() && it->second && it->second->active.load() && it->second->trusted.load()) {
            session = it->second;
        }
    }
    if (!session) return false;
    return session->channel->send_json("{\"type\":\"remote_keyframe\"}");
}

bool LanhubEngine::remote_send_video_frame(
    const std::string& peer_device_id,
    uint16_t width,
    uint16_t height,
    uint8_t codec,
    uint8_t is_keyframe,
    const uint8_t* data,
    size_t len
) {
    if (data == nullptr || len == 0) return false;
    /* Backpressure guard: drop non-keyframe delta frames if > 2 sends are queued */
    int inflight = video_in_flight_.fetch_add(1);
    if (inflight >= 2 && is_keyframe == 0) {
        video_in_flight_.fetch_sub(1);
        return true;
    }

    std::shared_ptr<PeerSession> session;
    {
        std::lock_guard<std::mutex> lock(state_mutex_);
        auto it = sessions_.find(peer_device_id);
        if (it != sessions_.end() && it->second && it->second->active.load() && it->second->trusted.load()) {
            session = it->second;
        }
    }
    bool ok = false;
    if (session && session->channel) {
        ok = session->channel->send_video_frame(width, height, codec, is_keyframe, data, len);
    }
    video_in_flight_.fetch_sub(1);
    return ok;
}

bool LanhubEngine::remote_send_input(const std::string& peer_device_id, const std::string& input_json) {
    if (input_json.empty()) return false;
    std::shared_ptr<PeerSession> session;
    {
        std::lock_guard<std::mutex> lock(state_mutex_);
        auto it = sessions_.find(peer_device_id);
        if (it != sessions_.end() && it->second && it->second->active.load() && it->second->trusted.load()) {
            session = it->second;
        }
    }
    if (!session) return false;
    std::string msg;
    msg.reserve(input_json.size() + 48);
    msg.append("{\"type\":\"remote_input\",\"payload_json\":");
    msg.append(json::quote(input_json));
    msg.push_back('}');
    return session->channel->send_json(msg);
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

void LanhubEngine::update_local_notifications(const std::string& notifications_json) {
    std::string normalized = notifications_json.empty() ? "[]" : notifications_json;
    std::vector<std::shared_ptr<PeerSession>> targets;
    {
        std::lock_guard<std::mutex> lock(state_mutex_);
        if (normalized == local_notifications_json_) {
            return;
        }
        local_notifications_json_ = normalized;
        for (const auto& [id, s] : sessions_) {
            if (s && s->active.load() && s->trusted.load()) {
                targets.push_back(s);
            }
        }
    }
    for (const auto& s : targets) {
        push_notifications_to_session(s);
    }
}

bool LanhubEngine::start_pair(const std::string& peer_device_id) {
    std::string ip;
    uint16_t port = 0;
    bool seen_lan = false;
    bool seen_relay = false;
    std::shared_ptr<PeerSession> existing;
    {
        std::lock_guard<std::mutex> lock(state_mutex_);
        auto it = peers_.find(peer_device_id);
        if (it == peers_.end()) {
            emit_log("error", "Cannot pair: peer not found (" + peer_device_id + ")");
            return false;
        }
        ip = it->second.ip_address;
        port = it->second.service_port;
        seen_lan = it->second.seen_on_lan;
        seen_relay = it->second.seen_on_relay;
        auto sit = sessions_.find(peer_device_id);
        if (sit != sessions_.end() && sit->second && sit->second->active.load()) {
            existing = sit->second;
        }
    }

    if (existing && existing->channel && existing->channel->is_open()) {
        std::string nonce_a = crypto::generate_nonce_hex(16);
        {
            std::lock_guard<std::mutex> lock(state_mutex_);
            PendingInitiatorPair p;
            p.peer_id = existing->peer_id;
            p.peer_name = existing->peer_name;
            p.nonce_a = nonce_a;
            p.fp_a = handshake_id_.fingerprint_hex;
            p.fp_b = existing->peer_fp;
            p.session = existing;
            initiator_pairs_["pending:" + existing->peer_id] = std::move(p);
        }
        std::string msg = "{\"type\":\"pair_init\",\"nonce_a\":" + json::quote(nonce_a) + "}";
        return existing->channel->send_json(msg);
    }

    emit_log("info", "Initiating 6-digit PIN pairing with " + peer_device_id.substr(0, 8));
    std::lock_guard<std::mutex> wlock(worker_mutex_);
    worker_threads_.emplace_back([this, peer_device_id, ip, port, seen_lan, seen_relay]() {
        int fd = -1;
        bool via_relay = false;
        if (seen_lan && !ip.empty() && ip != "relay") {
            fd = tcp_connect_ipv4(ip, port, 2500);
        }
        if (fd < 0 && seen_relay) {
            fd = open_relay_tunnel(peer_device_id);
            via_relay = (fd >= 0);
        }
        if (fd < 0) {
            emit_log("error", "Connect failed for pairing with " + peer_device_id);
            emit_event(
                LANHUB_EVENT_PAIR_RESULT,
                "{\"peer_id\":\"\",\"peer_name\":\"\",\"success\":false,\"error\":\"无法连接到设备（局域网/中继均不可达）\"}"
            );
            return;
        }
        run_peer_session(fd, false, via_relay ? "relay" : ip, true, via_relay);
    });
    return true;
}

bool LanhubEngine::submit_pair_pin(const std::string& session_id, const std::string& pin) {
    std::shared_ptr<PeerSession> session;
    std::string proof_a;
    {
        std::lock_guard<std::mutex> lock(state_mutex_);
        auto it = initiator_pairs_.find(session_id);
        if (it == initiator_pairs_.end()) {
            emit_log("error", "Pairing session not found: " + session_id);
            return false;
        }
        session = it->second.session.lock();
        if (!session || !session->active.load()) {
            initiator_pairs_.erase(it);
            return false;
        }
        it->second.submitted_pin = pin;
        proof_a = crypto::compute_pair_proof_a(
            pin, it->second.nonce_a, it->second.nonce_b, it->second.fp_a, it->second.fp_b
        );
    }

    std::string msg;
    msg.append("{\"type\":\"pair_verify\",\"session_id\":");
    msg.append(json::quote(session_id));
    msg.append(",\"proof_a\":");
    msg.append(json::quote(proof_a));
    msg.push_back('}');
    return session->channel->send_json(msg);
}

bool LanhubEngine::cancel_pair(const std::string& session_id) {
    std::shared_ptr<PeerSession> session;
    {
        std::lock_guard<std::mutex> lock(state_mutex_);
        auto it = initiator_pairs_.find(session_id);
        if (it != initiator_pairs_.end()) {
            session = it->second.session.lock();
            initiator_pairs_.erase(it);
        }
        responder_pairs_.erase(session_id);
    }
    if (session && session->channel) {
        session->channel->send_json("{\"type\":\"pair_cancel\",\"session_id\":" + json::quote(session_id) + "}");
    }
    return true;
}

bool LanhubEngine::unpair(const std::string& peer_device_id) {
    std::shared_ptr<PeerSession> session;
    {
        std::lock_guard<std::mutex> lock(state_mutex_);
        trusted_peers_.erase(peer_device_id);
        save_trusted_peers_locked();

        auto sit = sessions_.find(peer_device_id);
        if (sit != sessions_.end()) {
            session = sit->second;
            sessions_.erase(sit);
        }
        auto pit = peers_.find(peer_device_id);
        if (pit != peers_.end()) {
            pit->second.paired = false;
            pit->second.connected = false;
            pit->second.battery_pct = -1;
            pit->second.is_charging = false;
            pit->second.net_rx_bps = 0;
            pit->second.net_tx_bps = 0;
            pit->second.unread_notifications = -1;
        }
    }
    if (session && session->channel) {
        session->channel->send_json("{\"type\":\"unpair\"}");
        session->channel->close();
    }
    emit_log("info", "Unpaired peer " + peer_device_id);
    emit_peers_changed();
    return true;
}

bool LanhubEngine::send_clipboard_text(const std::string& text) {
    if (text.empty()) return false;
    std::string digest = crypto::to_hex(crypto::sha256(text));

    std::vector<std::shared_ptr<PeerSession>> targets;
    {
        std::lock_guard<std::mutex> lock(state_mutex_);
        if (digest == last_received_clip_sha256_) {
            return true; /* Anti-loop: already received this exact content */
        }
        for (const auto& [id, s] : sessions_) {
            if (s && s->active.load() && s->trusted.load()) {
                targets.push_back(s);
            }
        }
    }
    if (targets.empty()) return false;

    std::string clip_id = crypto::generate_uuid_v4();
    std::string msg;
    msg.reserve(text.size() + 160);
    msg.append("{\"type\":\"clipboard_text\",\"clip_id\":");
    msg.append(json::quote(clip_id));
    msg.append(",\"sha256\":");
    msg.append(json::quote(digest));
    msg.append(",\"text\":");
    msg.append(json::quote(text));
    msg.push_back('}');

    bool any_ok = false;
    for (const auto& s : targets) {
        if (s->channel->send_json(msg)) any_ok = true;
    }
    if (any_ok) {
        emit_log("info", "Synced clipboard text (" + std::to_string(text.size()) + " bytes) to " +
                             std::to_string(targets.size()) + " peer(s)");
    }
    return any_ok;
}

bool LanhubEngine::send_clipboard_image(const uint8_t* png_bytes, size_t png_len) {
    if (png_bytes == nullptr || png_len == 0) return false;
    std::string digest = crypto::to_hex(crypto::sha256(png_bytes, png_len));

    std::vector<std::shared_ptr<PeerSession>> targets;
    {
        std::lock_guard<std::mutex> lock(state_mutex_);
        if (digest == last_received_clip_sha256_) {
            return true;
        }
        for (const auto& [id, s] : sessions_) {
            if (s && s->active.load() && s->trusted.load()) {
                targets.push_back(s);
            }
        }
    }
    if (targets.empty()) return false;

    std::vector<uint8_t> owned(png_bytes, png_bytes + png_len);
    std::string fname = "clipboard_" + digest.substr(0, 8) + ".png";
    std::lock_guard<std::mutex> wlock(worker_mutex_);
    worker_threads_.emplace_back([this, targets, fname, data = std::move(owned)]() {
        stream_bytes_to_sessions(targets, "clipboard_image", fname, data.data(), data.size(), "");
    });
    return true;
}

bool LanhubEngine::send_image_file(
    const std::string& peer_device_id,
    const std::string& file_path,
    const std::string& display_name
) {
    std::vector<std::shared_ptr<PeerSession>> targets;
    {
        std::lock_guard<std::mutex> lock(state_mutex_);
        for (const auto& [id, s] : sessions_) {
            if (!s || !s->active.load() || !s->trusted.load()) continue;
            if (peer_device_id.empty() || peer_device_id == id) {
                targets.push_back(s);
            }
        }
    }
    if (targets.empty()) {
        emit_log("error", "No connected paired peer to receive image");
        return false;
    }

    std::string fname = display_name;
    if (fname.empty()) {
        fname = std::filesystem::path(file_path).filename().string();
    }
    fname = sanitize_filename(fname);

    std::lock_guard<std::mutex> wlock(worker_mutex_);
    worker_threads_.emplace_back([this, targets, file_path, fname]() {
        std::ifstream in(file_path, std::ios::binary | std::ios::ate);
        if (!in.is_open()) {
            emit_log("error", "Failed to open image file: " + file_path);
            return;
        }
        auto file_size = in.tellg();
        if (file_size <= 0) return;
        in.seekg(0);
        std::vector<uint8_t> bytes(static_cast<size_t>(file_size));
        if (!in.read(reinterpret_cast<char*>(bytes.data()), file_size)) {
            emit_log("error", "Failed to read image file: " + file_path);
            return;
        }
        stream_bytes_to_sessions(targets, "image_file", fname, bytes.data(), bytes.size(), file_path);
    });
    return true;
}

bool LanhubEngine::stream_bytes_to_sessions(
    const std::vector<std::shared_ptr<PeerSession>>& targets,
    const std::string& purpose,
    const std::string& file_name,
    const uint8_t* data,
    size_t len,
    const std::string& source_path
) {
    const std::string sha = crypto::to_hex(crypto::sha256(data, len));
    bool all_ok = true;

    for (const auto& session : targets) {
        const std::string tid = crypto::generate_uuid_v4();
        std::string start_msg;
        start_msg.append("{\"type\":\"transfer_start\",\"transfer_id\":");
        start_msg.append(json::quote(tid));
        start_msg.append(",\"purpose\":");
        start_msg.append(json::quote(purpose));
        start_msg.append(",\"file_name\":");
        start_msg.append(json::quote(file_name));
        start_msg.append(",\"total_bytes\":");
        start_msg.append(std::to_string(len));
        start_msg.append(",\"sha256\":");
        start_msg.append(json::quote(sha));
        start_msg.push_back('}');

        if (!session->channel->send_json(start_msg)) {
            all_ok = false;
            continue;
        }

        size_t sent = 0;
        int last_pct = -1;
        bool ok = true;
        while (sent < len && running_.load()) {
            size_t chunk = std::min(kChunkSize, len - sent);
            if (!session->channel->send_binary_chunk(tid, data + sent, chunk)) {
                ok = false;
                break;
            }
            sent += chunk;
            int pct = len > 0 ? static_cast<int>((sent * 100ULL) / len) : 100;
            if (purpose == "image_file" && (pct - last_pct >= 10 || sent == len)) {
                last_pct = pct;
                emit_transfer_progress(
                    "send", tid, session->peer_id, session->peer_name,
                    file_name, sent, len, false, true, source_path, ""
                );
            }
        }

        if (ok) {
            std::string end_msg = "{\"type\":\"transfer_end\",\"transfer_id\":" + json::quote(tid) + "}";
            ok = session->channel->send_json(end_msg);
        }

        if (purpose == "image_file") {
            emit_transfer_progress(
                "send", tid, session->peer_id, session->peer_name,
                file_name, sent, len, true, ok, source_path, ok ? "" : "发送中断"
            );
        }
        if (ok) {
            emit_log("info", "Sent " + purpose + " " + file_name + " (" + std::to_string(len) + " B) to " + session->peer_name);
        } else {
            all_ok = false;
        }
    }
    return all_ok;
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
                it->second.seen_on_lan = false;
                if (!it->second.seen_on_relay && !it->second.connected) {
                    log_msg = "Peer went offline: " + it->second.device_name + " (" + it->second.ip_address + ")";
                    peers_.erase(it);
                } else if (it->second.seen_on_relay) {
                    it->second.via_relay = true;
                }
                changed = true;
            }
        } else {
            auto now = std::chrono::steady_clock::now();
            bool is_trusted = trusted_peers_.count(beacon.device_id) > 0;
            auto it = peers_.find(beacon.device_id);
            if (it == peers_.end()) {
                PeerInfo info;
                info.device_id = beacon.device_id;
                info.device_name = beacon.device_name.empty() ? "Unknown Device" : beacon.device_name;
                info.os_name = beacon.os_name.empty() ? "unknown" : beacon.os_name;
                info.ip_address = beacon.ip_address;
                info.service_port = beacon.service_port;
                info.fp_short = beacon.fp_short;
                info.paired = is_trusted;
                info.connected = sessions_.count(beacon.device_id) > 0;
                info.seen_on_lan = true;
                info.via_relay = false;
                info.last_seen = now;
                info.last_lan_seen = now;
                log_msg = "Discovered LAN peer: " + info.device_name + " [" + info.os_name + "] @ " + info.ip_address;
                peers_.emplace(beacon.device_id, std::move(info));
                changed = true;
            } else {
                PeerInfo& info = it->second;
                info.last_seen = now;
                info.last_lan_seen = now;
                bool was_lan = info.seen_on_lan;
                info.seen_on_lan = true;
                if (!info.connected) info.via_relay = false;
                if (!was_lan ||
                    info.ip_address != beacon.ip_address ||
                    info.service_port != beacon.service_port ||
                    info.device_name != beacon.device_name ||
                    info.fp_short != beacon.fp_short ||
                    info.paired != is_trusted) {
                    info.ip_address = beacon.ip_address;
                    info.service_port = beacon.service_port;
                    if (!beacon.device_name.empty()) info.device_name = beacon.device_name;
                    if (!beacon.fp_short.empty()) info.fp_short = beacon.fp_short;
                    info.paired = is_trusted;
                    changed = true;
                }
            }
        }
    }

    if (!log_msg.empty()) emit_log("info", log_msg);
    if (changed) emit_peers_changed();
}

void LanhubEngine::accept_loop() {
    while (running_.load()) {
        std::string remote_ip;
        int client_fd = tcp_accept_timeout(listen_fd_, 300, remote_ip);
        if (client_fd == -2) continue;
        if (client_fd < 0) break;

        std::lock_guard<std::mutex> wlock(worker_mutex_);
        worker_threads_.emplace_back([this, client_fd, remote_ip]() {
            run_peer_session(client_fd, true, remote_ip, false, false);
        });
    }
}

void LanhubEngine::run_peer_session(int sock_fd, bool is_server, std::string remote_ip, bool initiate_pair, bool via_relay) {
    auto channel = std::make_shared<EncryptedChannel>(sock_fd);
    PeerHandshakeInfo peer_hs;
    if (!channel->handshake(is_server, handshake_id_, peer_hs)) {
        emit_log("warn", "Encrypted handshake failed with " + remote_ip);
        channel->close();
        if (initiate_pair) {
            emit_event(
                LANHUB_EVENT_PAIR_RESULT,
                "{\"peer_id\":\"\",\"peer_name\":\"\",\"success\":false,\"error\":\"加密握手失败\"}"
            );
        }
        return;
    }

    auto session = std::make_shared<PeerSession>();
    session->peer_id = peer_hs.device_id;
    session->peer_name = peer_hs.device_name;
    session->peer_os = peer_hs.os_name;
    session->peer_ip = remote_ip;
    session->peer_fp = peer_hs.fingerprint_hex;
    session->via_relay = via_relay;
    session->channel = channel;

    std::shared_ptr<PeerSession> displaced_session;
    bool trusted_now = false;
    {
        std::lock_guard<std::mutex> lock(state_mutex_);
        trusted_now = is_peer_trusted_locked(session->peer_id, session->peer_fp);
        session->trusted.store(trusted_now);

        auto old_it = sessions_.find(session->peer_id);
        if (old_it != sessions_.end() && old_it->second != session) {
            displaced_session = old_it->second;
            displaced_session->active.store(false);
        }
        sessions_[session->peer_id] = session;

        auto& p = peers_[session->peer_id];
        p.device_id = session->peer_id;
        p.device_name = session->peer_name;
        p.os_name = session->peer_os;
        if (!via_relay && !remote_ip.empty()) {
            p.ip_address = remote_ip;
            p.seen_on_lan = true;
            p.last_lan_seen = std::chrono::steady_clock::now();
        } else if (via_relay) {
            p.seen_on_relay = true;
            if (p.ip_address.empty()) p.ip_address = "relay";
        }
        p.via_relay = via_relay;
        p.fp_short = session->peer_fp.substr(0, 12);
        p.paired = trusted_now;
        p.connected = true;
        p.last_seen = std::chrono::steady_clock::now();
    }

    if (displaced_session && displaced_session->channel) {
        displaced_session->channel->close();
    }

    emit_log(
        "info",
        "Encrypted channel established with " + session->peer_name +
            (via_relay ? " [RELAY]" : " [LAN]") +
            (trusted_now ? " (trusted)" : " (unpaired)")
    );
    emit_peers_changed();

    if (trusted_now) {
        push_status_to_session(session);
        push_notifications_to_session(session);
    } else if (initiate_pair) {
        std::string nonce_a = crypto::generate_nonce_hex(16);
        {
            std::lock_guard<std::mutex> lock(state_mutex_);
            PendingInitiatorPair pending;
            pending.peer_id = session->peer_id;
            pending.peer_name = session->peer_name;
            pending.nonce_a = nonce_a;
            pending.fp_a = handshake_id_.fingerprint_hex;
            pending.fp_b = session->peer_fp;
            pending.session = session;
            initiator_pairs_["pending:" + session->peer_id] = std::move(pending);
        }
        std::string init_msg = "{\"type\":\"pair_init\",\"nonce_a\":" + json::quote(nonce_a) + "}";
        session->channel->send_json(init_msg);
    }

    DecryptedFrame frame;
    while (running_.load() && session->active.load()) {
        int rc = session->channel->recv_frame(frame);
        if (rc == 0) continue; /* idle timeout */
        if (rc < 0) break;

        if (frame.kind == FrameKind::Json) {
            handle_json_message(session, frame.json);
        } else if (frame.kind == FrameKind::BinaryChunk) {
            handle_binary_chunk(session, frame.transfer_id, frame.bytes);
        } else if (frame.kind == FrameKind::VideoFrame) {
            if (session->trusted.load() && !frame.bytes.empty()) {
                LanhubVideoCallback vcb = nullptr;
                void* vud = nullptr;
                {
                    std::lock_guard<std::mutex> lock(callback_mutex_);
                    vcb = video_callback_;
                    vud = video_callback_user_data_;
                }
                if (vcb != nullptr) {
                    vcb(
                        session->peer_id.c_str(),
                        frame.video_width,
                        frame.video_height,
                        frame.video_codec,
                        frame.video_keyframe,
                        frame.bytes.data(),
                        frame.bytes.size(),
                        vud
                    );
                }
            }
        }
    }

    session->active.store(false);
    session->channel->close();
    if (session->trusted.load()) {
        emit_event(
            LANHUB_EVENT_REMOTE_SESSION,
            "{\"action\":\"stop\",\"peer_id\":" + json::quote(session->peer_id) +
                ",\"peer_name\":" + json::quote(session->peer_name) + "}"
        );
    }

    bool removed = false;
    {
        std::lock_guard<std::mutex> lock(state_mutex_);
        auto it = sessions_.find(session->peer_id);
        if (it != sessions_.end() && it->second == session) {
            sessions_.erase(it);
            removed = true;
            auto pit = peers_.find(session->peer_id);
            if (pit != peers_.end()) {
                pit->second.connected = false;
            }
        }
    }
    if (removed) {
        emit_log("info", "Encrypted channel closed with " + session->peer_name);
        emit_peers_changed();
    }
}

void LanhubEngine::handle_json_message(const std::shared_ptr<PeerSession>& session, const std::string& msg_json) {
    auto fields = json::parse_flat_object(msg_json);
    const std::string type = fields["type"];
    if (type.empty()) return;

    if (type == "bye") {
        session->active.store(false);
        return;
    }

    /* ---------------- 6-digit PIN Mutual Pairing ---------------- */
    if (type == "pair_init") {
        std::string nonce_a = fields["nonce_a"];
        if (nonce_a.empty()) return;

        auto ps = crypto::PairingSession::create(
            session->peer_id,
            nonce_a,
            session->peer_fp,
            handshake_id_.fingerprint_hex,
            std::chrono::seconds(60)
        );
        std::string sid = ps.session_id;
        std::string nonce_b = ps.nonce_b;
        std::string pin = ps.pin;
        {
            std::lock_guard<std::mutex> lock(state_mutex_);
            responder_pairs_[sid] = std::move(ps);
        }

        std::string challenge;
        challenge.append("{\"type\":\"pair_challenge\",\"session_id\":");
        challenge.append(json::quote(sid));
        challenge.append(",\"nonce_b\":");
        challenge.append(json::quote(nonce_b));
        challenge.push_back('}');
        session->channel->send_json(challenge);

        std::string ui_event;
        ui_event.append("{\"peer_id\":");
        ui_event.append(json::quote(session->peer_id));
        ui_event.append(",\"peer_name\":");
        ui_event.append(json::quote(session->peer_name));
        ui_event.append(",\"session_id\":");
        ui_event.append(json::quote(sid));
        ui_event.append(",\"pin\":");
        ui_event.append(json::quote(pin));
        ui_event.append(",\"expires_in_sec\":60}");
        emit_log("info", "Pairing requested by " + session->peer_name + " (displaying 6-digit PIN)");
        emit_event(LANHUB_EVENT_PAIR_PIN_DISPLAY, ui_event);
        return;
    }

    if (type == "pair_challenge") {
        std::string sid = fields["session_id"];
        std::string nonce_b = fields["nonce_b"];
        if (sid.empty() || nonce_b.empty()) return;
        {
            std::lock_guard<std::mutex> lock(state_mutex_);
            std::string pending_key = "pending:" + session->peer_id;
            auto it = initiator_pairs_.find(pending_key);
            if (it == initiator_pairs_.end()) return;
            PendingInitiatorPair p = std::move(it->second);
            initiator_pairs_.erase(it);
            p.session_id = sid;
            p.nonce_b = nonce_b;
            initiator_pairs_[sid] = std::move(p);
        }

        std::string ui_event;
        ui_event.append("{\"peer_id\":");
        ui_event.append(json::quote(session->peer_id));
        ui_event.append(",\"peer_name\":");
        ui_event.append(json::quote(session->peer_name));
        ui_event.append(",\"session_id\":");
        ui_event.append(json::quote(sid));
        ui_event.push_back('}');
        emit_event(LANHUB_EVENT_PAIR_INPUT_REQUIRED, ui_event);
        return;
    }

    if (type == "pair_verify") {
        std::string sid = fields["session_id"];
        std::string proof_a = fields["proof_a"];

        crypto::PairVerifyStatus status = crypto::PairVerifyStatus::Expired;
        std::string proof_b;
        {
            std::lock_guard<std::mutex> lock(state_mutex_);
            auto it = responder_pairs_.find(sid);
            if (it != responder_pairs_.end()) {
                status = it->second.verify_initiator_proof(proof_a);
                if (status == crypto::PairVerifyStatus::Ok) {
                    proof_b = it->second.build_responder_proof();
                    responder_pairs_.erase(it);

                    TrustedPeer tp{session->peer_id, session->peer_fp, session->peer_name, session->peer_os};
                    trusted_peers_[session->peer_id] = std::move(tp);
                    save_trusted_peers_locked();

                    session->trusted.store(true);
                    auto pit = peers_.find(session->peer_id);
                    if (pit != peers_.end()) {
                        pit->second.paired = true;
                        pit->second.connected = true;
                    }
                } else if (status != crypto::PairVerifyStatus::InvalidProof) {
                    responder_pairs_.erase(it);
                }
            }
        }

        if (status == crypto::PairVerifyStatus::Ok) {
            std::string ok_msg;
            ok_msg.append("{\"type\":\"pair_ok\",\"session_id\":");
            ok_msg.append(json::quote(sid));
            ok_msg.append(",\"proof_b\":");
            ok_msg.append(json::quote(proof_b));
            ok_msg.push_back('}');
            session->channel->send_json(ok_msg);

            emit_log("info", "Paired successfully with " + session->peer_name);
            emit_event(
                LANHUB_EVENT_PAIR_RESULT,
                "{\"peer_id\":" + json::quote(session->peer_id) +
                    ",\"peer_name\":" + json::quote(session->peer_name) +
                    ",\"success\":true,\"error\":\"\"}"
            );
            emit_peers_changed();
            push_status_to_session(session);
            push_notifications_to_session(session);
        } else {
            std::string reason = (status == crypto::PairVerifyStatus::Expired)
                                     ? "配对码已过期"
                                     : (status == crypto::PairVerifyStatus::TooManyAttempts
                                            ? "错误次数过多，请重新发起配对"
                                            : "配对码错误，请重试");
            std::string err_msg;
            err_msg.append("{\"type\":\"pair_err\",\"session_id\":");
            err_msg.append(json::quote(sid));
            err_msg.append(",\"fatal\":");
            err_msg.append(status == crypto::PairVerifyStatus::InvalidProof ? "false" : "true");
            err_msg.append(",\"reason\":");
            err_msg.append(json::quote(reason));
            err_msg.push_back('}');
            session->channel->send_json(err_msg);

            if (status != crypto::PairVerifyStatus::InvalidProof) {
                emit_event(
                    LANHUB_EVENT_PAIR_RESULT,
                    "{\"peer_id\":" + json::quote(session->peer_id) +
                        ",\"peer_name\":" + json::quote(session->peer_name) +
                        ",\"success\":false,\"error\":" + json::quote(reason) + "}"
                );
            }
        }
        return;
    }

    if (type == "pair_ok") {
        std::string sid = fields["session_id"];
        std::string proof_b = fields["proof_b"];
        bool verified = false;
        {
            std::lock_guard<std::mutex> lock(state_mutex_);
            auto it = initiator_pairs_.find(sid);
            if (it != initiator_pairs_.end()) {
                std::string expected_b = crypto::compute_pair_proof_b(
                    it->second.submitted_pin,
                    it->second.nonce_a,
                    it->second.nonce_b,
                    it->second.fp_a,
                    it->second.fp_b
                );
                if (crypto::constant_time_equal(expected_b, proof_b)) {
                    verified = true;
                    TrustedPeer tp{session->peer_id, session->peer_fp, session->peer_name, session->peer_os};
                    trusted_peers_[session->peer_id] = std::move(tp);
                    save_trusted_peers_locked();

                    session->trusted.store(true);
                    auto pit = peers_.find(session->peer_id);
                    if (pit != peers_.end()) {
                        pit->second.paired = true;
                        pit->second.connected = true;
                    }
                }
                initiator_pairs_.erase(it);
            }
        }

        if (verified) {
            emit_log("info", "Mutual PIN verification passed with " + session->peer_name);
            emit_event(
                LANHUB_EVENT_PAIR_RESULT,
                "{\"peer_id\":" + json::quote(session->peer_id) +
                    ",\"peer_name\":" + json::quote(session->peer_name) +
                    ",\"success\":true,\"error\":\"\"}"
            );
            emit_peers_changed();
            push_status_to_session(session);
            push_notifications_to_session(session);
        } else {
            emit_event(
                LANHUB_EVENT_PAIR_RESULT,
                "{\"peer_id\":" + json::quote(session->peer_id) +
                    ",\"peer_name\":" + json::quote(session->peer_name) +
                    ",\"success\":false,\"error\":\"对端双向签名校验失败\"}"
            );
        }
        return;
    }

    if (type == "pair_err") {
        std::string sid = fields["session_id"];
        std::string reason = fields["reason"];
        bool fatal = (fields["fatal"] == "true");
        if (fatal) {
            std::lock_guard<std::mutex> lock(state_mutex_);
            initiator_pairs_.erase(sid);
        }
        emit_event(
            LANHUB_EVENT_PAIR_RESULT,
            "{\"peer_id\":" + json::quote(session->peer_id) +
                ",\"peer_name\":" + json::quote(session->peer_name) +
                ",\"success\":false,\"fatal\":" + (fatal ? "true" : "false") +
                ",\"error\":" + json::quote(reason) + "}"
        );
        return;
    }

    if (type == "pair_cancel") {
        std::string sid = fields["session_id"];
        {
            std::lock_guard<std::mutex> lock(state_mutex_);
            responder_pairs_.erase(sid);
            initiator_pairs_.erase(sid);
        }
        emit_event(
            LANHUB_EVENT_PAIR_RESULT,
            "{\"peer_id\":" + json::quote(session->peer_id) +
                ",\"peer_name\":" + json::quote(session->peer_name) +
                ",\"success\":false,\"fatal\":true,\"error\":\"对方已取消配对\"}"
        );
        return;
    }

    if (type == "unpair") {
        {
            std::lock_guard<std::mutex> lock(state_mutex_);
            trusted_peers_.erase(session->peer_id);
            save_trusted_peers_locked();
            auto pit = peers_.find(session->peer_id);
            if (pit != peers_.end()) {
                pit->second.paired = false;
                pit->second.connected = false;
                pit->second.battery_pct = -1;
                pit->second.is_charging = false;
                pit->second.net_rx_bps = 0;
                pit->second.net_tx_bps = 0;
                pit->second.unread_notifications = -1;
            }
        }
        session->trusted.store(false);
        session->active.store(false);
        emit_log("info", "Remote peer unpaired: " + session->peer_name);
        emit_peers_changed();
        return;
    }

    /* ---------------- Authenticated-Only Business Messages ---------------- */
    if (!session->trusted.load()) {
        emit_log("warn", "Rejected unauthenticated message '" + type + "' from " + session->peer_name);
        return;
    }

    if (type == "status_update") {
        {
            std::lock_guard<std::mutex> lock(state_mutex_);
            auto& p = peers_[session->peer_id];
            p.device_id = session->peer_id;
            p.device_name = session->peer_name;
            p.os_name = session->peer_os;
            p.paired = true;
            p.connected = true;
            p.battery_pct = static_cast<int32_t>(parse_i64(fields, "battery_pct", -1));
            p.is_charging = (fields["is_charging"] == "true" || fields["is_charging"] == "1");
            p.net_rx_bps = parse_u64(fields, "net_rx_bps", 0);
            p.net_tx_bps = parse_u64(fields, "net_tx_bps", 0);
            p.unread_notifications = static_cast<int32_t>(parse_i64(fields, "unread_notifications", -1));
            p.last_seen = std::chrono::steady_clock::now();
        }
        emit_peers_changed();
        return;
    }

    if (type == "notifications_sync") {
        std::string items_json = fields["items_json"];
        if (items_json.empty()) items_json = "[]";
        std::string ev;
        ev.reserve(items_json.size() + 128);
        ev.append("{\"peer_id\":");
        ev.append(json::quote(session->peer_id));
        ev.append(",\"peer_name\":");
        ev.append(json::quote(session->peer_name));
        ev.append(",\"items_json\":");
        ev.append(json::quote(items_json));
        ev.push_back('}');
        emit_event(LANHUB_EVENT_NOTIFICATIONS_RECEIVED, ev);
        return;
    }

    if (type == "remote_start" || type == "remote_stop" || type == "remote_keyframe") {
        std::string action = (type == "remote_start") ? "start" : ((type == "remote_stop") ? "stop" : "keyframe");
        std::string ev;
        ev.reserve(200);
        ev.append("{\"action\":");
        ev.append(json::quote(action));
        ev.append(",\"peer_id\":");
        ev.append(json::quote(session->peer_id));
        ev.append(",\"peer_name\":");
        ev.append(json::quote(session->peer_name));
        ev.append(",\"max_fps\":");
        ev.append(std::to_string(parse_i64(fields, "max_fps", 25)));
        ev.append(",\"max_width\":");
        ev.append(std::to_string(parse_i64(fields, "max_width", 1280)));
        ev.append(",\"bitrate_kbps\":");
        ev.append(std::to_string(parse_i64(fields, "bitrate_kbps", 3000)));
        ev.append(",\"prefer_codec\":");
        ev.append(std::to_string(parse_i64(fields, "prefer_codec", 1)));
        ev.push_back('}');
        emit_log("info", "Remote session " + action + " from " + session->peer_name);
        emit_event(LANHUB_EVENT_REMOTE_SESSION, ev);
        return;
    }

    if (type == "remote_input") {
        std::string payload = fields["payload_json"];
        if (!payload.empty()) {
            emit_event(LANHUB_EVENT_REMOTE_INPUT, payload);
        }
        return;
    }

    if (type == "clipboard_text") {
        std::string text = fields["text"];
        std::string sha = fields["sha256"];
        std::string clip_id = fields["clip_id"];
        if (sha.empty()) sha = crypto::to_hex(crypto::sha256(text));
        {
            std::lock_guard<std::mutex> lock(state_mutex_);
            last_received_clip_sha256_ = sha;
        }
        std::string ev;
        ev.reserve(text.size() + 200);
        ev.append("{\"kind\":\"text\",\"clip_id\":");
        ev.append(json::quote(clip_id));
        ev.append(",\"source_device_id\":");
        ev.append(json::quote(session->peer_id));
        ev.append(",\"source_device_name\":");
        ev.append(json::quote(session->peer_name));
        ev.append(",\"sha256\":");
        ev.append(json::quote(sha));
        ev.append(",\"text\":");
        ev.append(json::quote(text));
        ev.push_back('}');
        emit_log("info", "Received clipboard text from " + session->peer_name);
        emit_event(LANHUB_EVENT_CLIPBOARD_RECEIVED, ev);
        return;
    }

    if (type == "transfer_start") {
        std::string tid = fields["transfer_id"];
        std::string purpose = fields["purpose"];
        std::string fname = sanitize_filename(fields["file_name"]);
        std::string sha = fields["sha256"];
        uint64_t total_bytes = parse_u64(fields, "total_bytes", 0);
        if (tid.empty() || total_bytes == 0 || total_bytes > 100ULL * 1024ULL * 1024ULL) return;

        std::string subdir = (purpose == "clipboard_image") ? "clipboard" : "received_images";
        std::string saved_path = make_receive_path(subdir, fname);

        auto tr = std::make_unique<IncomingTransfer>();
        tr->transfer_id = tid;
        tr->purpose = purpose;
        tr->peer_id = session->peer_id;
        tr->peer_name = session->peer_name;
        tr->file_name = fname;
        tr->saved_path = saved_path;
        tr->expected_sha256 = sha;
        tr->total_bytes = total_bytes;
        tr->file.open(saved_path, std::ios::binary | std::ios::trunc);
        if (!tr->file.is_open()) {
            emit_log("error", "Cannot open output path for incoming image: " + saved_path);
            return;
        }

        {
            std::lock_guard<std::mutex> lock(state_mutex_);
            incoming_transfers_[tid] = std::move(tr);
        }
        if (purpose == "image_file") {
            emit_transfer_progress(
                "recv", tid, session->peer_id, session->peer_name,
                fname, 0, total_bytes, false, true, saved_path, ""
            );
        }
        return;
    }

    if (type == "transfer_end") {
        std::string tid = fields["transfer_id"];
        std::unique_ptr<IncomingTransfer> tr;
        {
            std::lock_guard<std::mutex> lock(state_mutex_);
            auto it = incoming_transfers_.find(tid);
            if (it == incoming_transfers_.end()) return;
            tr = std::move(it->second);
            incoming_transfers_.erase(it);
        }
        if (tr->file.is_open()) {
            tr->file.flush();
            tr->file.close();
        }

        /* Verify SHA-256 integrity */
        bool integrity_ok = false;
        std::string actual_sha;
        try {
            std::ifstream check(tr->saved_path, std::ios::binary | std::ios::ate);
            if (check.is_open()) {
                auto sz = check.tellg();
                check.seekg(0);
                std::vector<uint8_t> buf(static_cast<size_t>(sz));
                if (sz > 0 && check.read(reinterpret_cast<char*>(buf.data()), sz)) {
                    actual_sha = crypto::to_hex(crypto::sha256(buf.data(), buf.size()));
                    integrity_ok = tr->expected_sha256.empty() ||
                                   crypto::constant_time_equal(actual_sha, tr->expected_sha256);
                }
            }
        } catch (...) {
        }

        if (tr->purpose == "clipboard_image") {
            if (integrity_ok) {
                {
                    std::lock_guard<std::mutex> lock(state_mutex_);
                    last_received_clip_sha256_ = actual_sha;
                }
                std::string ev;
                ev.append("{\"kind\":\"image\",\"clip_id\":");
                ev.append(json::quote(tr->transfer_id));
                ev.append(",\"source_device_id\":");
                ev.append(json::quote(tr->peer_id));
                ev.append(",\"source_device_name\":");
                ev.append(json::quote(tr->peer_name));
                ev.append(",\"sha256\":");
                ev.append(json::quote(actual_sha));
                ev.append(",\"file_path\":");
                ev.append(json::quote(tr->saved_path));
                ev.append(",\"byte_size\":");
                ev.append(std::to_string(tr->received_bytes));
                ev.push_back('}');
                emit_log("info", "Received clipboard image from " + tr->peer_name);
                emit_event(LANHUB_EVENT_CLIPBOARD_RECEIVED, ev);
            }
        } else {
            emit_transfer_progress(
                "recv", tr->transfer_id, tr->peer_id, tr->peer_name,
                tr->file_name, tr->received_bytes, tr->total_bytes,
                true, integrity_ok, tr->saved_path, integrity_ok ? "" : "SHA-256 校验失败"
            );
            emit_log(
                integrity_ok ? "info" : "error",
                std::string(integrity_ok ? "Received image " : "Corrupted image ") +
                    tr->file_name + " from " + tr->peer_name
            );
        }
    }
}

void LanhubEngine::handle_binary_chunk(
    const std::shared_ptr<PeerSession>& session,
    const std::string& transfer_id,
    const std::vector<uint8_t>& bytes
) {
    if (!session->trusted.load() || bytes.empty()) return;

    bool should_emit = false;
    std::string peer_id, peer_name, file_name, saved_path;
    uint64_t done_bytes = 0, total_bytes = 0;

    {
        std::lock_guard<std::mutex> lock(state_mutex_);
        auto it = incoming_transfers_.find(transfer_id);
        if (it == incoming_transfers_.end() || !it->second || !it->second->file.is_open()) {
            return;
        }
        auto& tr = *it->second;
        tr.file.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
        tr.received_bytes += bytes.size();

        if (tr.purpose == "image_file" && tr.total_bytes > 0) {
            int pct = static_cast<int>((tr.received_bytes * 100ULL) / tr.total_bytes);
            if (pct - tr.last_reported_pct >= 10) {
                tr.last_reported_pct = pct;
                should_emit = true;
                peer_id = tr.peer_id;
                peer_name = tr.peer_name;
                file_name = tr.file_name;
                saved_path = tr.saved_path;
                done_bytes = tr.received_bytes;
                total_bytes = tr.total_bytes;
            }
        }
    }

    if (should_emit) {
        emit_transfer_progress(
            "recv", transfer_id, peer_id, peer_name,
            file_name, done_bytes, total_bytes, false, true, saved_path, ""
        );
    }
}

void LanhubEngine::push_status_to_session(const std::shared_ptr<PeerSession>& session) {
    LanhubLocalStatus st{};
    {
        std::lock_guard<std::mutex> lock(state_mutex_);
        st = local_status_;
    }
    std::string msg;
    msg.reserve(160);
    msg.append("{\"type\":\"status_update\",\"battery_pct\":");
    msg.append(std::to_string(st.battery_pct));
    msg.append(",\"is_charging\":");
    msg.append(st.is_charging ? "true" : "false");
    msg.append(",\"net_rx_bps\":");
    msg.append(std::to_string(st.net_rx_bps));
    msg.append(",\"net_tx_bps\":");
    msg.append(std::to_string(st.net_tx_bps));
    msg.append(",\"unread_notifications\":");
    msg.append(std::to_string(st.unread_notifications));
    msg.push_back('}');
    session->channel->send_json(msg);
}

void LanhubEngine::push_notifications_to_session(const std::shared_ptr<PeerSession>& session) {
    std::string notifs;
    {
        std::lock_guard<std::mutex> lock(state_mutex_);
        notifs = local_notifications_json_;
    }
    std::string msg;
    msg.reserve(notifs.size() + 64);
    msg.append("{\"type\":\"notifications_sync\",\"items_json\":");
    msg.append(json::quote(notifs));
    msg.push_back('}');
    session->channel->send_json(msg);
}

void LanhubEngine::sync_and_prune_loop() {
    using namespace std::chrono_literals;
    int ticks = 0;
    while (running_.load()) {
        std::this_thread::sleep_for(500ms);
        if (!running_.load()) break;

        bool changed = false;
        std::vector<std::shared_ptr<PeerSession>> trusted_sessions;
        struct ReconnectTarget {
            std::string peer_id;
            std::string ip;
            uint16_t port = 53317;
            bool seen_lan = false;
            bool seen_relay = false;
        };
        std::vector<ReconnectTarget> reconnect_targets;

        auto now = std::chrono::steady_clock::now();
        ++ticks;

        {
            std::lock_guard<std::mutex> lock(state_mutex_);
            for (auto it = peers_.begin(); it != peers_.end();) {
                bool has_live_session = sessions_.count(it->first) > 0;
                if (it->second.seen_on_lan && (now - it->second.last_lan_seen > kPeerTimeout)) {
                    it->second.seen_on_lan = false;
                    if (it->second.seen_on_relay) {
                        it->second.via_relay = true;
                        changed = true;
                    }
                }
                if (!has_live_session && !it->second.seen_on_lan && !it->second.seen_on_relay &&
                    (now - it->second.last_seen > kPeerTimeout)) {
                    it = peers_.erase(it);
                    changed = true;
                } else {
                    if (ticks % 4 == 0 && it->second.paired && !has_live_session &&
                        (it->second.seen_on_lan || it->second.seen_on_relay)) {
                        /* Prefer smaller device_id to avoid dual connect races; fallback every 8 ticks */
                        if (identity_.device_id < it->first || ticks % 8 == 0) {
                            reconnect_targets.push_back(ReconnectTarget{
                                it->first,
                                it->second.ip_address,
                                it->second.service_port,
                                it->second.seen_on_lan,
                                it->second.seen_on_relay
                            });
                        }
                    }
                    ++it;
                }
            }

            if (ticks % 4 == 0) { /* every 2 seconds */
                for (const auto& kv : sessions_) {
                    const auto& s = kv.second;
                    if (s && s->active.load() && s->trusted.load()) {
                        trusted_sessions.push_back(s);
                    }
                }
            }
        }

        if (changed) {
            emit_peers_changed();
        }

        for (const auto& s : trusted_sessions) {
            push_status_to_session(s);
        }

        for (const auto& target : reconnect_targets) {
            std::string peer_id = target.peer_id;
            std::string ip = target.ip;
            uint16_t port = target.port;
            bool seen_lan = target.seen_lan;
            bool seen_relay = target.seen_relay;
            std::lock_guard<std::mutex> wlock(worker_mutex_);
            worker_threads_.emplace_back([this, peer_id, ip, port, seen_lan, seen_relay]() {
                int fd = -1;
                bool via_relay = false;
                if (seen_lan && !ip.empty() && ip != "relay") {
                    fd = tcp_connect_ipv4(ip, port, 2000);
                }
                if (fd < 0 && seen_relay) {
                    fd = open_relay_tunnel(peer_id);
                    via_relay = (fd >= 0);
                }
                if (fd >= 0) {
                    run_peer_session(fd, false, via_relay ? "relay" : ip, false, via_relay);
                }
            });
        }
    }
}

void LanhubEngine::load_relay_config() {
    if (data_dir_.empty()) return;
    try {
        std::filesystem::path p = std::filesystem::path(data_dir_) / "relay.cfg";
        if (!std::filesystem::exists(p)) return;
        std::ifstream in(p);
        std::string host_line, port_line, token_line;
        std::getline(in, host_line);
        std::getline(in, port_line);
        std::getline(in, token_line);
        host_line = trim(host_line);
        port_line = trim(port_line);
        token_line = trim(token_line);
        uint16_t port = 0;
        if (!port_line.empty()) {
            try { port = static_cast<uint16_t>(std::stoi(port_line)); } catch (...) { port = 0; }
        }
        std::lock_guard<std::mutex> lock(relay_mutex_);
        if (!host_line.empty() && port > 0) {
            relay_host_ = host_line;
            relay_port_ = port;
            relay_token_ = token_line;
            relay_status_text_ = "连接中继中...";
        }
    } catch (...) {
    }
}

void LanhubEngine::save_relay_config_locked() const {
    if (data_dir_.empty()) return;
    try {
        std::filesystem::path dir(data_dir_);
        std::filesystem::create_directories(dir);
        std::filesystem::path p = dir / "relay.cfg";
        if (relay_host_.empty() || relay_port_ == 0) {
            std::error_code ec;
            std::filesystem::remove(p, ec);
            return;
        }
        std::ofstream out(p, std::ios::trunc);
        if (out.is_open()) {
            out << relay_host_ << "\n" << relay_port_ << "\n" << relay_token_ << "\n";
        }
    } catch (...) {
    }
}

bool LanhubEngine::set_relay_config(const std::string& host, uint16_t port, const std::string& token) {
    std::string clean_host = trim(host);
    std::string clean_token = trim(token);
    bool enabled = (!clean_host.empty() && port > 0);
    int fd_to_close = -1;
    {
        std::lock_guard<std::mutex> lock(relay_mutex_);
        relay_host_ = enabled ? clean_host : "";
        relay_port_ = enabled ? port : 0;
        relay_token_ = enabled ? clean_token : "";
        relay_connected_ = false;
        relay_status_text_ = enabled ? ("正在连接 " + relay_host_ + ":" + std::to_string(relay_port_)) : "未配置（仅局域网）";
        fd_to_close = relay_ctrl_fd_;
        relay_ctrl_fd_ = -1;
        save_relay_config_locked();
        relay_generation_.fetch_add(1);
    }
    if (fd_to_close >= 0) {
        tcp_close_fd(fd_to_close);
    }
    emit_log("info", enabled ? ("Relay server configured: " + clean_host + ":" + std::to_string(port) + " (LAN still active)")
                             : "Relay server cleared (LAN-only mode)");
    emit_relay_status();
    return true;
}

std::string LanhubEngine::get_relay_config_json() const {
    std::lock_guard<std::mutex> lock(relay_mutex_);
    bool enabled = (!relay_host_.empty() && relay_port_ > 0);
    std::string out;
    out.reserve(256);
    out.append("{\"enabled\":");
    out.append(enabled ? "true" : "false");
    out.append(",\"connected\":");
    out.append(relay_connected_ ? "true" : "false");
    out.append(",\"host\":");
    out.append(json::quote(relay_host_));
    out.append(",\"port\":");
    out.append(std::to_string(relay_port_));
    out.append(",\"token\":");
    out.append(json::quote(relay_token_));
    out.append(",\"status\":");
    out.append(json::quote(relay_status_text_));
    out.push_back('}');
    return out;
}

void LanhubEngine::emit_relay_status() {
    emit_event(LANHUB_EVENT_RELAY_STATUS, get_relay_config_json());
}

int LanhubEngine::open_relay_tunnel(const std::string& target_peer_id) {
    std::string host, token;
    uint16_t port = 0;
    {
        std::lock_guard<std::mutex> lock(relay_mutex_);
        host = relay_host_;
        port = relay_port_;
        token = relay_token_;
    }
    if (host.empty() || port == 0) return -1;

    int fd = tcp_connect_host(host, port, 4000);
    if (fd < 0) return -1;

    std::string ch_line;
    if (tcp_recv_line_timeout(fd, ch_line, 5000) != 1) {
        tcp_close_fd(fd);
        return -1;
    }
    auto ch = json::parse_flat_object(ch_line);
    std::string nonce = ch["nonce"];
    if (ch["type"] != "relay_challenge" || nonce.empty()) {
        tcp_close_fd(fd);
        return -1;
    }

    std::string tid = crypto::generate_nonce_hex(12);
    std::string room = relay_room_id(token);
    std::string auth = relay_auth_mac(token, nonce, tid);
    std::string req = "{\"type\":\"relay_open\",\"tunnel_id\":" + json::quote(tid) +
                      ",\"from_id\":" + json::quote(identity_.device_id) +
                      ",\"to_id\":" + json::quote(target_peer_id) +
                      ",\"room\":" + json::quote(room) +
                      ",\"auth\":" + json::quote(auth) + "}";
    if (!tcp_send_line(fd, req)) {
        tcp_close_fd(fd);
        return -1;
    }

    std::string resp_line;
    if (tcp_recv_line_timeout(fd, resp_line, 12000) != 1) {
        tcp_close_fd(fd);
        return -1;
    }
    auto resp = json::parse_flat_object(resp_line);
    if (resp["type"] != "relay_ready") {
        tcp_close_fd(fd);
        return -1;
    }
    return fd;
}

int LanhubEngine::accept_relay_tunnel(const std::string& tunnel_id) {
    std::string host, token;
    uint16_t port = 0;
    {
        std::lock_guard<std::mutex> lock(relay_mutex_);
        host = relay_host_;
        port = relay_port_;
        token = relay_token_;
    }
    if (host.empty() || port == 0) return -1;

    int fd = tcp_connect_host(host, port, 4000);
    if (fd < 0) return -1;

    std::string ch_line;
    if (tcp_recv_line_timeout(fd, ch_line, 5000) != 1) {
        tcp_close_fd(fd);
        return -1;
    }
    auto ch = json::parse_flat_object(ch_line);
    std::string nonce = ch["nonce"];
    if (ch["type"] != "relay_challenge" || nonce.empty()) {
        tcp_close_fd(fd);
        return -1;
    }

    std::string room = relay_room_id(token);
    std::string auth = relay_auth_mac(token, nonce, tunnel_id);
    std::string req = "{\"type\":\"relay_accept\",\"tunnel_id\":" + json::quote(tunnel_id) +
                      ",\"device_id\":" + json::quote(identity_.device_id) +
                      ",\"room\":" + json::quote(room) +
                      ",\"auth\":" + json::quote(auth) + "}";
    if (!tcp_send_line(fd, req)) {
        tcp_close_fd(fd);
        return -1;
    }

    std::string resp_line;
    if (tcp_recv_line_timeout(fd, resp_line, 8000) != 1) {
        tcp_close_fd(fd);
        return -1;
    }
    auto resp = json::parse_flat_object(resp_line);
    if (resp["type"] != "relay_ready") {
        tcp_close_fd(fd);
        return -1;
    }
    return fd;
}

void LanhubEngine::relay_loop() {
    using namespace std::chrono_literals;
    while (running_.load()) {
        std::string host, token;
        uint16_t port = 0;
        uint64_t gen = relay_generation_.load();
        {
            std::lock_guard<std::mutex> lock(relay_mutex_);
            host = relay_host_;
            port = relay_port_;
            token = relay_token_;
        }

        if (host.empty() || port == 0) {
            std::this_thread::sleep_for(250ms);
            continue;
        }

        int fd = tcp_connect_host(host, port, 4000);
        if (fd < 0) {
            {
                std::lock_guard<std::mutex> lock(relay_mutex_);
                if (relay_generation_.load() == gen) {
                    relay_connected_ = false;
                    relay_status_text_ = "无法连接 " + host + ":" + std::to_string(port) + "（重试中）";
                }
            }
            emit_relay_status();
            for (int i = 0; i < 12 && running_.load() && relay_generation_.load() == gen; ++i) {
                std::this_thread::sleep_for(250ms);
            }
            continue;
        }

        {
            std::lock_guard<std::mutex> lock(relay_mutex_);
            if (relay_generation_.load() != gen || !running_.load()) {
                tcp_close_fd(fd);
                continue;
            }
            relay_ctrl_fd_ = fd;
        }

        bool registered = false;
        std::string err_text;
        std::string line;
        if (tcp_recv_line_timeout(fd, line, 6000) == 1) {
            auto ch = json::parse_flat_object(line);
            std::string nonce = ch["nonce"];
            if (ch["type"] == "relay_challenge" && !nonce.empty()) {
                std::string room = relay_room_id(token);
                std::string auth = relay_auth_mac(token, nonce, identity_.device_id);
                std::string reg = "{\"type\":\"relay_register\",\"device_id\":" + json::quote(identity_.device_id) +
                                  ",\"device_name\":" + json::quote(identity_.device_name) +
                                  ",\"os\":" + json::quote(identity_.os_name) +
                                  ",\"fp_short\":" + json::quote(identity_.fp_short) +
                                  ",\"room\":" + json::quote(room) +
                                  ",\"auth\":" + json::quote(auth) + "}";
                if (tcp_send_line(fd, reg) && tcp_recv_line_timeout(fd, line, 6000) == 1) {
                    auto resp = json::parse_flat_object(line);
                    if (resp["type"] == "relay_ok") {
                        registered = true;
                    } else {
                        err_text = resp["error"].empty() ? "鉴权失败" : resp["error"];
                    }
                }
            }
        }

        if (!registered) {
            {
                std::lock_guard<std::mutex> lock(relay_mutex_);
                if (relay_ctrl_fd_ == fd) relay_ctrl_fd_ = -1;
                if (relay_generation_.load() == gen) {
                    relay_connected_ = false;
                    relay_status_text_ = (err_text == "invalid_token") ? "接入密钥错误" : "中继握手失败（重试中）";
                }
            }
            tcp_close_fd(fd);
            emit_relay_status();
            for (int i = 0; i < 16 && running_.load() && relay_generation_.load() == gen; ++i) {
                std::this_thread::sleep_for(250ms);
            }
            continue;
        }

        {
            std::lock_guard<std::mutex> lock(relay_mutex_);
            if (relay_generation_.load() == gen) {
                relay_connected_ = true;
                relay_status_text_ = "已连接 " + host + ":" + std::to_string(port);
            }
        }
        emit_log("info", "Connected to additive relay server " + host + ":" + std::to_string(port));
        emit_relay_status();

        auto last_ping = std::chrono::steady_clock::now();
        while (running_.load() && relay_generation_.load() == gen) {
            int rc = tcp_recv_line_timeout(fd, line, 2000);
            if (rc < 0) break;
            if (rc == 0) {
                auto now = std::chrono::steady_clock::now();
                if (now - last_ping >= std::chrono::seconds(20)) {
                    last_ping = now;
                    if (!tcp_send_line(fd, "{\"type\":\"relay_ping\"}")) break;
                }
                continue;
            }

            auto msg = json::parse_flat_object(line);
            std::string type = msg["type"];
            if (type == "relay_peers") {
                auto peer_objs = split_json_objects_array(line, "peers");
                std::map<std::string, bool> present;
                bool changed = false;
                auto now = std::chrono::steady_clock::now();
                {
                    std::lock_guard<std::mutex> lock(state_mutex_);
                    for (const auto& obj_str : peer_objs) {
                        auto f = json::parse_flat_object(obj_str);
                        std::string pid = f["device_id"];
                        if (pid.empty() || pid == identity_.device_id) continue;
                        present[pid] = true;
                        bool is_trusted = trusted_peers_.count(pid) > 0;
                        auto it = peers_.find(pid);
                        if (it == peers_.end()) {
                            PeerInfo info;
                            info.device_id = pid;
                            info.device_name = f["device_name"].empty() ? "Remote Device" : f["device_name"];
                            info.os_name = f["os"].empty() ? "unknown" : f["os"];
                            info.ip_address = "relay";
                            info.service_port = 0;
                            info.fp_short = f["fp_short"];
                            info.paired = is_trusted;
                            info.connected = sessions_.count(pid) > 0;
                            info.seen_on_lan = false;
                            info.seen_on_relay = true;
                            info.via_relay = true;
                            info.last_seen = now;
                            peers_.emplace(pid, std::move(info));
                            changed = true;
                        } else {
                            PeerInfo& info = it->second;
                            if (!info.seen_on_relay) changed = true;
                            info.seen_on_relay = true;
                            info.last_seen = now;
                            if (!f["device_name"].empty() && info.device_name != f["device_name"]) {
                                info.device_name = f["device_name"];
                                changed = true;
                            }
                            if (!f["fp_short"].empty() && info.fp_short != f["fp_short"]) {
                                info.fp_short = f["fp_short"];
                                changed = true;
                            }
                            if (info.paired != is_trusted) {
                                info.paired = is_trusted;
                                changed = true;
                            }
                            if (!info.seen_on_lan && !info.connected) {
                                info.via_relay = true;
                            }
                        }
                    }

                    for (auto it = peers_.begin(); it != peers_.end();) {
                        if (it->second.seen_on_relay && present.count(it->first) == 0) {
                            it->second.seen_on_relay = false;
                            bool has_live = sessions_.count(it->first) > 0;
                            if (!it->second.seen_on_lan && !has_live) {
                                it = peers_.erase(it);
                                changed = true;
                                continue;
                            }
                            changed = true;
                        }
                        ++it;
                    }
                }
                if (changed) emit_peers_changed();
            } else if (type == "relay_incoming") {
                std::string tid = msg["tunnel_id"];
                if (!tid.empty()) {
                    std::lock_guard<std::mutex> wlock(worker_mutex_);
                    worker_threads_.emplace_back([this, tid]() {
                        int tfd = accept_relay_tunnel(tid);
                        if (tfd >= 0) {
                            run_peer_session(tfd, true, "relay", false, true);
                        }
                    });
                }
            }
        }

        {
            std::lock_guard<std::mutex> lock(relay_mutex_);
            if (relay_ctrl_fd_ == fd) relay_ctrl_fd_ = -1;
            relay_connected_ = false;
            if (relay_generation_.load() == gen && !relay_host_.empty() && relay_port_ > 0) {
                relay_status_text_ = "中继已断开（重连中）";
            }
        }
        tcp_close_fd(fd);

        /* Clear relay-only peers that have no live session */
        bool peers_pruned = false;
        {
            std::lock_guard<std::mutex> lock(state_mutex_);
            for (auto it = peers_.begin(); it != peers_.end();) {
                if (it->second.seen_on_relay) {
                    it->second.seen_on_relay = false;
                    if (!it->second.seen_on_lan && sessions_.count(it->first) == 0) {
                        it = peers_.erase(it);
                        peers_pruned = true;
                        continue;
                    }
                }
                ++it;
            }
        }
        if (peers_pruned) emit_peers_changed();
        emit_relay_status();

        for (int i = 0; i < 12 && running_.load() && relay_generation_.load() == gen; ++i) {
            std::this_thread::sleep_for(250ms);
        }
    }
}

std::string LanhubEngine::sanitize_filename(const std::string& name) {
    std::string clean;
    for (char c : name) {
        if (c == '/' || c == '\\' || c == ':' || c == '\0') {
            clean.push_back('_');
        } else {
            clean.push_back(c);
        }
    }
    if (clean.empty() || clean == "." || clean == "..") {
        return "image_" + crypto::generate_nonce_hex(4) + ".png";
    }
    return clean;
}

std::string LanhubEngine::make_receive_path(const std::string& subdir, const std::string& file_name) const {
    std::filesystem::path base = data_dir_.empty()
                                     ? std::filesystem::temp_directory_path() / "lanhub"
                                     : std::filesystem::path(data_dir_);
    std::filesystem::path dir = base / subdir;
    try {
        std::filesystem::create_directories(dir);
    } catch (...) {
    }
    std::filesystem::path candidate = dir / file_name;
    if (!std::filesystem::exists(candidate)) {
        return candidate.string();
    }
    std::string stem = candidate.stem().string();
    std::string ext = candidate.extension().string();
    return (dir / (stem + "_" + crypto::generate_nonce_hex(3) + ext)).string();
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
    emit_event(LANHUB_EVENT_PEERS_CHANGED, get_peers_json());
}

void LanhubEngine::emit_transfer_progress(
    const std::string& direction,
    const std::string& transfer_id,
    const std::string& peer_id,
    const std::string& peer_name,
    const std::string& file_name,
    uint64_t done_bytes,
    uint64_t total_bytes,
    bool done,
    bool ok,
    const std::string& saved_path,
    const std::string& error
) {
    int pct = total_bytes > 0 ? static_cast<int>((done_bytes * 100ULL) / total_bytes) : (done ? 100 : 0);
    std::string ev;
    ev.reserve(320);
    ev.append("{\"direction\":");
    ev.append(json::quote(direction));
    ev.append(",\"transfer_id\":");
    ev.append(json::quote(transfer_id));
    ev.append(",\"peer_id\":");
    ev.append(json::quote(peer_id));
    ev.append(",\"peer_name\":");
    ev.append(json::quote(peer_name));
    ev.append(",\"file_name\":");
    ev.append(json::quote(file_name));
    ev.append(",\"bytes_transferred\":");
    ev.append(std::to_string(done_bytes));
    ev.append(",\"total_bytes\":");
    ev.append(std::to_string(total_bytes));
    ev.append(",\"progress\":");
    ev.append(std::to_string(pct));
    ev.append(",\"done\":");
    ev.append(done ? "true" : "false");
    ev.append(",\"ok\":");
    ev.append(ok ? "true" : "false");
    ev.append(",\"saved_path\":");
    ev.append(json::quote(saved_path));
    ev.append(",\"error\":");
    ev.append(json::quote(error));
    ev.push_back('}');
    emit_event(LANHUB_EVENT_TRANSFER_PROGRESS, ev);
}

std::string LanhubEngine::serialize_peers_locked() const {
    std::string out;
    out.reserve(peers_.size() * 220 + 32);
    out.append("{\"peers\":[");
    bool first = true;
    for (const auto& [id, p] : peers_) {
        if (!first) out.push_back(',');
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
        out.append(",\"connected\":");
        out.append(p.connected ? "true" : "false");
        out.append(",\"via_relay\":");
        out.append(p.via_relay ? "true" : "false");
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
