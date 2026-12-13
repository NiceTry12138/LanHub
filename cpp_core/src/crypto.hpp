#pragma once

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace lanhub::crypto {

using Digest32 = std::array<uint8_t, 32>;

Digest32 sha256(const uint8_t* data, size_t len);
Digest32 sha256(std::string_view data);

Digest32 hmac_sha256(
    const uint8_t* key,
    size_t key_len,
    const uint8_t* msg,
    size_t msg_len
);
Digest32 hmac_sha256(std::string_view key, std::string_view msg);

std::string to_hex(const uint8_t* data, size_t len);
std::string to_hex(const Digest32& digest);

bool constant_time_equal(std::string_view a, std::string_view b);
void random_bytes(uint8_t* out, size_t len);
std::string generate_uuid_v4();
std::string generate_pin_6();
std::string generate_nonce_hex(size_t byte_len = 16);

/* Mutual 6-digit PIN pairing proofs bound to both peers' TLS cert fingerprints */
std::string compute_pair_proof_a(
    std::string_view pin,
    std::string_view nonce_a,
    std::string_view nonce_b,
    std::string_view fp_a,
    std::string_view fp_b
);

std::string compute_pair_proof_b(
    std::string_view pin,
    std::string_view nonce_a,
    std::string_view nonce_b,
    std::string_view fp_a,
    std::string_view fp_b
);

enum class PairVerifyStatus {
    Ok,
    Expired,
    TooManyAttempts,
    InvalidProof,
};

struct PairingSession {
    std::string session_id;
    std::string peer_device_id;
    std::string nonce_a;
    std::string nonce_b;
    std::string fp_a;
    std::string fp_b;
    std::string pin;
    int attempts = 0;
    int max_attempts = 3;
    std::chrono::steady_clock::time_point expires_at;

    static PairingSession create(
        std::string peer_device_id,
        std::string nonce_a,
        std::string fp_a,
        std::string fp_b,
        std::chrono::seconds ttl = std::chrono::seconds(60)
    );

    PairVerifyStatus verify_initiator_proof(
        std::string_view proof_a,
        std::chrono::steady_clock::time_point now = std::chrono::steady_clock::now()
    );

    std::string build_responder_proof() const;
};

} // namespace lanhub::crypto
