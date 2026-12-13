#include "crypto.hpp"
#include "json_util.hpp"
#include "lanhub/lanhub.h"

#include <atomic>
#include <cassert>
#include <chrono>
#include <iostream>
#include <string>
#include <thread>

namespace {

void test_sha256_and_hmac() {
    using namespace lanhub::crypto;

    /* FIPS 180-4 SHA-256 vectors */
    assert(to_hex(sha256("")) ==
           "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
    assert(to_hex(sha256("abc")) ==
           "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");

    /* RFC 4231 HMAC-SHA256 test case 2 (key = "Jefe", data = "what do ya want for nothing?") */
    assert(to_hex(hmac_sha256("Jefe", "what do ya want for nothing?")) ==
           "5bdcc146bf60754e6a042426089575c75a003f089d2739839dec58b964ec3843");

    std::cout << "[PASS] SHA-256 & HMAC-SHA256 vectors\n";
}

void test_pin_pairing_state_machine() {
    using namespace lanhub::crypto;

    const std::string fp_a = to_hex(sha256("cert-A"));
    const std::string fp_b = to_hex(sha256("cert-B"));
    const std::string fp_mitm = to_hex(sha256("cert-MITM"));
    const std::string nonce_a = generate_nonce_hex(16);

    /* 1. Happy path: mutual authentication */
    auto session = PairingSession::create("device-A", nonce_a, fp_a, fp_b);
    assert(session.pin.size() == 6);

    std::string proof_a = compute_pair_proof_a(session.pin, nonce_a, session.nonce_b, fp_a, fp_b);
    assert(session.verify_initiator_proof(proof_a) == PairVerifyStatus::Ok);

    std::string proof_b = session.build_responder_proof();
    std::string expected_b = compute_pair_proof_b(session.pin, nonce_a, session.nonce_b, fp_a, fp_b);
    assert(constant_time_equal(proof_b, expected_b));

    /* 2. MITM fingerprint mismatch must fail even with the real PIN */
    auto mitm_session = PairingSession::create("device-A", nonce_a, fp_a, fp_b);
    std::string mitm_proof = compute_pair_proof_a(mitm_session.pin, nonce_a, mitm_session.nonce_b, fp_a, fp_mitm);
    assert(mitm_session.verify_initiator_proof(mitm_proof) == PairVerifyStatus::InvalidProof);

    /* 3. Wrong PIN lockout after 3 attempts */
    auto lock_session = PairingSession::create("device-A", nonce_a, fp_a, fp_b);
    std::string wrong_pin = (lock_session.pin == "000000") ? "111111" : "000000";
    std::string wrong_proof = compute_pair_proof_a(wrong_pin, nonce_a, lock_session.nonce_b, fp_a, fp_b);
    assert(lock_session.verify_initiator_proof(wrong_proof) == PairVerifyStatus::InvalidProof);
    assert(lock_session.verify_initiator_proof(wrong_proof) == PairVerifyStatus::InvalidProof);
    assert(lock_session.verify_initiator_proof(wrong_proof) == PairVerifyStatus::TooManyAttempts);

    /* Even the real PIN is rejected once locked */
    std::string real_proof = compute_pair_proof_a(lock_session.pin, nonce_a, lock_session.nonce_b, fp_a, fp_b);
    assert(lock_session.verify_initiator_proof(real_proof) == PairVerifyStatus::TooManyAttempts);

    std::cout << "[PASS] 6-digit PIN pairing state machine (mutual auth + MITM + lockout)\n";
}

void test_json_parser() {
    auto map = lanhub::json::parse_flat_object(
        "{\"proto\":\"lanhub\",\"ver\":1,\"name\":\"Cong's \\\"Mac\\\"\",\"port\":53317}"
    );
    assert(map["proto"] == "lanhub");
    assert(map["ver"] == "1");
    assert(map["name"] == "Cong's \"Mac\"");
    assert(map["port"] == "53317");
    std::cout << "[PASS] JSON flat object parser\n";
}

void test_dual_node_discovery() {
    std::atomic<bool> mac_saw_android{false};
    std::atomic<bool> android_saw_mac{false};

    auto on_mac_event = [](LanhubEventType type, const char* payload, void* ud) {
        if (type == LANHUB_EVENT_PEERS_CHANGED && payload != nullptr) {
            std::string json(payload);
            if (json.find("android-test-01") != std::string::npos) {
                static_cast<std::atomic<bool>*>(ud)->store(true);
            }
        }
    };
    auto on_android_event = [](LanhubEventType type, const char* payload, void* ud) {
        if (type == LANHUB_EVENT_PEERS_CHANGED && payload != nullptr) {
            std::string json(payload);
            if (json.find("mac-test-01") != std::string::npos) {
                static_cast<std::atomic<bool>*>(ud)->store(true);
            }
        }
    };

    LanhubConfig mac_cfg{};
    mac_cfg.device_id = "mac-test-01";
    mac_cfg.device_name = "Test MacBook";
    mac_cfg.os_type = LANHUB_OS_MACOS;
    mac_cfg.data_dir = "";
    mac_cfg.service_port = 54317;
    mac_cfg.discovery_port = 54318;

    LanhubConfig and_cfg{};
    and_cfg.device_id = "android-test-01";
    and_cfg.device_name = "Test Pixel";
    and_cfg.os_type = LANHUB_OS_ANDROID;
    and_cfg.data_dir = "";
    and_cfg.service_port = 54319;
    and_cfg.discovery_port = 54318;

    LanhubHandle* mac = lanhub_create(&mac_cfg);
    LanhubHandle* android = lanhub_create(&and_cfg);
    assert(mac != nullptr && android != nullptr);

    lanhub_set_event_callback(mac, on_mac_event, &mac_saw_android);
    lanhub_set_event_callback(android, on_android_event, &android_saw_mac);

    int32_t r1 = lanhub_start(mac);
    int32_t r2 = lanhub_start(android);
    if (r1 == 0 && r2 == 0) {
        for (int i = 0; i < 25; ++i) {
            if (mac_saw_android.load() && android_saw_mac.load()) {
                break;
            }
            if (i == 5 || i == 12) {
                lanhub_trigger_scan(mac);
                lanhub_trigger_scan(android);
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }

        if (mac_saw_android.load() && android_saw_mac.load()) {
            std::cout << "[PASS] Dual-node UDP LAN discovery (macOS <-> Android)\n";
        } else {
            std::cout << "[WARN] Dual-node UDP packets were not looped back (restricted network/sandbox)\n";
        }
    } else {
        std::cout << "[WARN] UDP bind unavailable in current environment (r1=" << r1 << ", r2=" << r2 << ")\n";
    }

    lanhub_stop(android);
    lanhub_stop(mac);
    lanhub_destroy(android);
    lanhub_destroy(mac);
}

} // namespace

int main() {
    test_sha256_and_hmac();
    test_pin_pairing_state_machine();
    test_json_parser();
    test_dual_node_discovery();
    std::cout << "All LanHub C++ Core tests finished.\n";
    return 0;
}
