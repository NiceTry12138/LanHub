#pragma once

#include "aead_transport.hpp"
#include "crypto.hpp"
#include "discovery.hpp"
#include "lanhub/lanhub.h"

#include <atomic>
#include <chrono>
#include <fstream>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

namespace lanhub {

struct PeerInfo {
    std::string device_id;
    std::string device_name;
    std::string os_name;
    std::string ip_address;
    uint16_t service_port = 53317;
    std::string fp_short;
    bool paired = false;
    bool connected = false;
    bool seen_on_lan = false;
    bool seen_on_relay = false;
    bool via_relay = false;
    int32_t battery_pct = -1;
    bool is_charging = false;
    uint64_t net_rx_bps = 0;
    uint64_t net_tx_bps = 0;
    int32_t unread_notifications = -1;
    std::chrono::steady_clock::time_point last_seen;
    std::chrono::steady_clock::time_point last_lan_seen;
};

struct TrustedPeer {
    std::string device_id;
    std::string fingerprint_hex;
    std::string device_name;
    std::string os_name;
};

struct PeerSession {
    std::string peer_id;
    std::string peer_name;
    std::string peer_os;
    std::string peer_ip;
    std::string peer_fp;
    bool via_relay = false;
    std::shared_ptr<EncryptedChannel> channel;
    std::atomic<bool> trusted{false};
    std::atomic<bool> active{true};
};

struct PendingInitiatorPair {
    std::string session_id;
    std::string peer_id;
    std::string peer_name;
    std::string nonce_a;
    std::string nonce_b;
    std::string fp_a;
    std::string fp_b;
    std::string submitted_pin;
    std::weak_ptr<PeerSession> session;
};

struct IncomingTransfer {
    std::string transfer_id;
    std::string purpose; /* "image_file" or "clipboard_image" */
    std::string peer_id;
    std::string peer_name;
    std::string file_name;
    std::string saved_path;
    std::string expected_sha256;
    uint64_t total_bytes = 0;
    uint64_t received_bytes = 0;
    std::ofstream file;
    int last_reported_pct = -1;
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
    void set_video_callback(LanhubVideoCallback cb, void* user_data);
    void trigger_scan();
    void update_local_status(const LanhubLocalStatus& status);
    void update_local_notifications(const std::string& notifications_json);

    /* Pairing & Trust */
    bool start_pair(const std::string& peer_device_id);
    bool submit_pair_pin(const std::string& session_id, const std::string& pin);
    bool cancel_pair(const std::string& session_id);
    bool unpair(const std::string& peer_device_id);

    /* Clipboard & Image Transfer */
    bool send_clipboard_text(const std::string& text);
    bool send_clipboard_image(const uint8_t* png_bytes, size_t png_len);
    bool send_image_file(
        const std::string& peer_device_id,
        const std::string& file_path,
        const std::string& display_name
    );

    /* Remote Control */
    bool remote_request_start(
        const std::string& peer_device_id,
        int32_t max_fps,
        int32_t max_width,
        int32_t bitrate_kbps,
        uint8_t prefer_codec = LANHUB_CODEC_H264_ANNEXB
    );
    bool remote_request_stop(const std::string& peer_device_id);
    bool remote_request_keyframe(const std::string& peer_device_id);
    bool remote_send_video_frame(
        const std::string& peer_device_id,
        uint16_t width,
        uint16_t height,
        uint8_t codec,
        uint8_t is_keyframe,
        const uint8_t* data,
        size_t len
    );
    bool remote_send_input(const std::string& peer_device_id, const std::string& input_json);

    /* Optional Additive Relay Server (LAN remains active alongside relay) */
    bool set_relay_config(const std::string& host, uint16_t port, const std::string& token);
    std::string get_relay_config_json() const;

    const std::string& device_id() const { return identity_.device_id; }
    const std::string& fp_short() const { return identity_.fp_short; }
    uint16_t service_port() const { return identity_.service_port; }
    std::string get_peers_json() const;

private:
    static std::string os_type_to_string(LanhubOsType os);
    std::string load_or_create_device_id(const std::string& requested_id, const std::string& data_dir);
    void load_or_create_identity_keys(const std::string& data_dir);
    void load_trusted_peers();
    void save_trusted_peers_locked() const;
    bool is_peer_trusted_locked(const std::string& peer_id, const std::string& fp_hex) const;

    void on_beacon(const DiscoveredBeacon& beacon);
    void accept_loop();
    void sync_and_prune_loop();
    void relay_loop();
    void load_relay_config();
    void save_relay_config_locked() const;
    void emit_relay_status();
    int open_relay_tunnel(const std::string& target_peer_id);
    int accept_relay_tunnel(const std::string& tunnel_id);
    void run_peer_session(int sock_fd, bool is_server, std::string remote_ip, bool initiate_pair, bool via_relay = false);
    void handle_json_message(const std::shared_ptr<PeerSession>& session, const std::string& msg_json);
    void handle_binary_chunk(const std::shared_ptr<PeerSession>& session, const std::string& transfer_id, const std::vector<uint8_t>& bytes);
    void push_status_to_session(const std::shared_ptr<PeerSession>& session);
    void push_notifications_to_session(const std::shared_ptr<PeerSession>& session);

    bool stream_bytes_to_sessions(
        const std::vector<std::shared_ptr<PeerSession>>& targets,
        const std::string& purpose,
        const std::string& file_name,
        const uint8_t* data,
        size_t len,
        const std::string& source_path
    );

    std::string make_receive_path(const std::string& subdir, const std::string& file_name) const;
    static std::string sanitize_filename(const std::string& name);

    void emit_event(LanhubEventType type, const std::string& json_payload);
    void emit_log(const std::string& level, const std::string& message);
    void emit_peers_changed();
    void emit_transfer_progress(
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
    );
    std::string serialize_peers_locked() const;

    DiscoveryIdentity identity_;
    HandshakeIdentity handshake_id_;
    std::string data_dir_;
    uint16_t discovery_port_ = 53318;

    mutable std::mutex callback_mutex_;
    LanhubEventCallback callback_ = nullptr;
    void* callback_user_data_ = nullptr;
    LanhubVideoCallback video_callback_ = nullptr;
    void* video_callback_user_data_ = nullptr;
    std::atomic<int> video_in_flight_{0};

    mutable std::mutex state_mutex_;
    LanhubLocalStatus local_status_{-1, 0, 0, 0, -1};
    std::string local_notifications_json_ = "[]";
    std::map<std::string, PeerInfo> peers_;
    std::map<std::string, TrustedPeer> trusted_peers_;
    std::map<std::string, std::shared_ptr<PeerSession>> sessions_;

    /* Pairing states */
    std::map<std::string, crypto::PairingSession> responder_pairs_;
    std::map<std::string, PendingInitiatorPair> initiator_pairs_;

    /* Clipboard loop prevention */
    std::string last_received_clip_sha256_;

    /* Active incoming file/clipboard transfers */
    std::unordered_map<std::string, std::unique_ptr<IncomingTransfer>> incoming_transfers_;

    std::atomic<bool> running_{false};
    int listen_fd_ = -1;
    std::unique_ptr<DiscoveryService> discovery_;
    std::thread accept_thread_;
    std::thread sync_thread_;
    std::thread relay_thread_;

    /* Additive relay server state */
    mutable std::mutex relay_mutex_;
    std::string relay_host_;
    uint16_t relay_port_ = 0;
    std::string relay_token_;
    bool relay_connected_ = false;
    std::string relay_status_text_ = "未配置（仅局域网）";
    int relay_ctrl_fd_ = -1;
    std::atomic<uint64_t> relay_generation_{0};

    std::mutex worker_mutex_;
    std::vector<std::thread> worker_threads_;
};

} // namespace lanhub
