#pragma once

#include "crypto.hpp"

#include <array>
#include <cstdint>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

namespace lanhub::crypto {

using Key32 = std::array<uint8_t, 32>;
using Nonce12 = std::array<uint8_t, 12>;
using Tag16 = std::array<uint8_t, 16>;

/* RFC 7748 X25519 Elliptic Curve Diffie-Hellman */
Key32 x25519(const Key32& scalar, const Key32& u_coord);
Key32 x25519_public_from_private(const Key32& priv);
Key32 generate_x25519_private_key();

/* RFC 5869 HKDF-SHA256 */
Digest32 hkdf_extract(const uint8_t* salt, size_t salt_len, const uint8_t* ikm, size_t ikm_len);
std::vector<uint8_t> hkdf_expand(const Digest32& prk, std::string_view info, size_t out_len);

/* RFC 8439 ChaCha20-Poly1305 AEAD */
std::vector<uint8_t> chacha20_poly1305_encrypt(
    const Key32& key,
    const Nonce12& nonce,
    const uint8_t* aad,
    size_t aad_len,
    const uint8_t* plaintext,
    size_t plaintext_len
);

bool chacha20_poly1305_decrypt(
    const Key32& key,
    const Nonce12& nonce,
    const uint8_t* aad,
    size_t aad_len,
    const uint8_t* ciphertext_and_tag,
    size_t total_len,
    std::vector<uint8_t>& out_plaintext
);

bool from_hex_32(std::string_view hex, Key32& out);

} // namespace lanhub::crypto

namespace lanhub {

enum class FrameKind : uint8_t {
    Json = 0x01,
    BinaryChunk = 0x02,
    VideoFrame = 0x03
};

struct DecryptedFrame {
    FrameKind kind = FrameKind::Json;
    std::string json;             /* Filled when kind == Json */
    std::string transfer_id;      /* Filled when kind == BinaryChunk */
    uint16_t video_width = 0;     /* Filled when kind == VideoFrame */
    uint16_t video_height = 0;    /* Filled when kind == VideoFrame */
    uint8_t video_codec = 0;      /* Filled when kind == VideoFrame */
    uint8_t video_keyframe = 0;   /* Filled when kind == VideoFrame */
    std::vector<uint8_t> bytes;   /* Filled when kind == BinaryChunk or VideoFrame */
};

struct HandshakeIdentity {
    std::string device_id;
    std::string device_name;
    std::string os_name;
    crypto::Key32 static_priv{};
    crypto::Key32 static_pub{};
    std::string fingerprint_hex;  /* 64-char SHA-256 of static_pub */
};

struct PeerHandshakeInfo {
    std::string device_id;
    std::string device_name;
    std::string os_name;
    std::string remote_ip;
    crypto::Key32 static_pub{};
    std::string fingerprint_hex;
};

/* Authenticated, AEAD-encrypted framed TCP channel (X25519 + HKDF-SHA256 + ChaCha20-Poly1305) */
class EncryptedChannel {
public:
    explicit EncryptedChannel(int sock_fd);
    ~EncryptedChannel();

    EncryptedChannel(const EncryptedChannel&) = delete;
    EncryptedChannel& operator=(const EncryptedChannel&) = delete;

    bool handshake(bool is_server, const HandshakeIdentity& local_id, PeerHandshakeInfo& out_peer);

    bool send_json(std::string_view json);
    bool send_binary_chunk(std::string_view transfer_id, const uint8_t* data, size_t len);
    bool send_video_frame(
        uint16_t width,
        uint16_t height,
        uint8_t codec,
        uint8_t is_keyframe,
        const uint8_t* data,
        size_t len
    );

    /* Returns: 1 = frame received, 0 = idle timeout, -1 = EOF/error */
    int recv_frame(DecryptedFrame& out_frame);

    void close();
    bool is_open() const;

private:
    bool send_encrypted_payload(const uint8_t* plain, size_t len);
    bool send_raw_frame(const uint8_t* data, size_t len);
    int recv_raw_frame(std::vector<uint8_t>& out, size_t max_len);

    int sock_fd_ = -1;
    std::mutex send_mutex_;
    crypto::Key32 tx_key_{};
    crypto::Key32 rx_key_{};
    uint64_t tx_counter_ = 0;
    uint64_t rx_counter_ = 0;
    bool handshake_done_ = false;
};

/* Cross-platform TCP socket helpers */
int tcp_listen_ipv4(uint16_t preferred_port, uint16_t& out_bound_port);
/* Returns: >= 0 client fd, -2 timeout, -1 fatal error */
int tcp_accept_timeout(int listen_fd, int timeout_ms, std::string& out_peer_ip);
int tcp_connect_ipv4(const std::string& ip, uint16_t port, int timeout_ms = 3000);
int tcp_connect_host(const std::string& host, uint16_t port, int timeout_ms = 3000);
bool tcp_send_line(int fd, std::string_view line);
/* Returns: 1 = line read, 0 = timeout, -1 = EOF/error */
int tcp_recv_line_timeout(int fd, std::string& out_line, int timeout_ms, size_t max_len = 65536);
void tcp_close_fd(int fd);

} // namespace lanhub
