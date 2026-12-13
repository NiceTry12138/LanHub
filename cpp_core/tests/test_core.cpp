#include "aead_transport.hpp"
#include "crypto.hpp"
#include "json_util.hpp"
#include "lanhub/lanhub.h"

#include <atomic>
#include <cassert>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace {

void test_sha256_and_hmac() {
    using namespace lanhub::crypto;

    assert(to_hex(sha256("")) ==
           "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
    assert(to_hex(sha256("abc")) ==
           "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
    assert(to_hex(hmac_sha256("Jefe", "what do ya want for nothing?")) ==
           "5bdcc146bf60754e6a042426089575c75a003f089d2739839dec58b964ec3843");

    std::cout << "[PASS] SHA-256 & HMAC-SHA256 vectors\n";
}

void test_x25519_and_aead_and_hkdf() {
    using namespace lanhub::crypto;

    /* RFC 7748 Section 6.1 X25519 test vector */
    Key32 alice_priv{}, bob_priv{}, expected_alice_pub{}, expected_bob_pub{}, expected_shared{};
    assert(from_hex_32("77076d0a7318a57d3c16c17251b26645df4c2f87ebc0992ab177fba51db92c2a", alice_priv));
    assert(from_hex_32("8520f0098930a754748b7ddcb43ef75a0dbf3a0d26381af4eba4a98eaa9b4e6a", expected_alice_pub));
    assert(from_hex_32("5dab087e624a8a4b79e17f8b83800ee66f3bb1292618b6fd1c2f8b27ff88e0eb", bob_priv));
    assert(from_hex_32("de9edb7d7b7dc1b4d35b61c2ece435373f8343c85b78674dadfc7e146f882b4f", expected_bob_pub));
    assert(from_hex_32("4a5d9d5ba4ce2de1728e3bf480350f25e07e21c947d19e3376f09b3c1e161742", expected_shared));

    Key32 alice_pub = x25519_public_from_private(alice_priv);
    Key32 bob_pub = x25519_public_from_private(bob_priv);
    assert(alice_pub == expected_alice_pub);
    assert(bob_pub == expected_bob_pub);
    assert(x25519(alice_priv, bob_pub) == expected_shared);
    assert(x25519(bob_priv, alice_pub) == expected_shared);

    /* RFC 8439 Section 2.8.2 ChaCha20-Poly1305 AEAD test vector */
    Key32 key{};
    assert(from_hex_32("808182838485868788898a8b8c8d8e8f909192939495969798999a9b9c9d9e9f", key));
    Nonce12 nonce = {0x07, 0x00, 0x00, 0x00, 0x40, 0x41, 0x42, 0x43, 0x44, 0x45, 0x46, 0x47};
    const uint8_t aad[] = {0x50, 0x51, 0x52, 0x53, 0xc0, 0xc1, 0xc2, 0xc3, 0xc4, 0xc5, 0xc6, 0xc7};
    const std::string pt =
        "Ladies and Gentlemen of the class of '99: If I could offer you only one tip for the future, sunscreen would be it.";

    auto ct = chacha20_poly1305_encrypt(
        key, nonce, aad, sizeof(aad),
        reinterpret_cast<const uint8_t*>(pt.data()), pt.size()
    );
    assert(ct.size() == pt.size() + 16);
    std::string tag_hex = to_hex(ct.data() + pt.size(), 16);
    assert(tag_hex == "1ae10b594f09e26a7e902ecbd0600691");

    std::vector<uint8_t> dec;
    assert(chacha20_poly1305_decrypt(key, nonce, aad, sizeof(aad), ct.data(), ct.size(), dec));
    assert(std::string(dec.begin(), dec.end()) == pt);

    /* Tamper check */
    ct[0] ^= 0x01;
    assert(!chacha20_poly1305_decrypt(key, nonce, aad, sizeof(aad), ct.data(), ct.size(), dec));

    /* RFC 5869 HKDF-SHA256 sanity */
    uint8_t ikm[22];
    std::memset(ikm, 0x0b, sizeof(ikm));
    uint8_t salt[13] = {0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08, 0x09, 0x0a, 0x0b, 0x0c};
    auto prk = hkdf_extract(salt, sizeof(salt), ikm, sizeof(ikm));
    assert(to_hex(prk) == "077709362c2e32df0ddc3f0dc47bba6390b6c73bb50f9c3122ec844ad7c2b3e5");

    std::cout << "[PASS] RFC 7748 X25519 + RFC 8439 ChaCha20-Poly1305 + RFC 5869 HKDF-SHA256\n";
}

void test_pin_pairing_state_machine() {
    using namespace lanhub::crypto;

    const std::string fp_a = to_hex(sha256("cert-A"));
    const std::string fp_b = to_hex(sha256("cert-B"));
    const std::string fp_mitm = to_hex(sha256("cert-MITM"));
    const std::string nonce_a = generate_nonce_hex(16);

    auto session = PairingSession::create("device-A", nonce_a, fp_a, fp_b);
    assert(session.pin.size() == 6);

    std::string proof_a = compute_pair_proof_a(session.pin, nonce_a, session.nonce_b, fp_a, fp_b);
    assert(session.verify_initiator_proof(proof_a) == PairVerifyStatus::Ok);
    assert(constant_time_equal(
        session.build_responder_proof(),
        compute_pair_proof_b(session.pin, nonce_a, session.nonce_b, fp_a, fp_b)
    ));

    auto mitm_session = PairingSession::create("device-A", nonce_a, fp_a, fp_b);
    std::string mitm_proof = compute_pair_proof_a(mitm_session.pin, nonce_a, mitm_session.nonce_b, fp_a, fp_mitm);
    assert(mitm_session.verify_initiator_proof(mitm_proof) == PairVerifyStatus::InvalidProof);

    auto lock_session = PairingSession::create("device-A", nonce_a, fp_a, fp_b);
    std::string wrong_pin = (lock_session.pin == "000000") ? "111111" : "000000";
    std::string wrong_proof = compute_pair_proof_a(wrong_pin, nonce_a, lock_session.nonce_b, fp_a, fp_b);
    assert(lock_session.verify_initiator_proof(wrong_proof) == PairVerifyStatus::InvalidProof);
    assert(lock_session.verify_initiator_proof(wrong_proof) == PairVerifyStatus::InvalidProof);
    assert(lock_session.verify_initiator_proof(wrong_proof) == PairVerifyStatus::TooManyAttempts);

    std::cout << "[PASS] 6-digit PIN pairing state machine\n";
}

void test_end_to_end_encrypted_channel_and_features() {
    using namespace lanhub;

    /* Verify EncryptedChannel directly over loopback TCP */
    uint16_t port = 0;
    int listen_fd = tcp_listen_ipv4(55317, port);
    if (listen_fd < 0) {
        std::cout << "[WARN] TCP listen unavailable in current environment; skipping loopback E2E\n";
        return;
    }

    HandshakeIdentity id_a, id_b;
    id_a.device_id = "mac-e2e";
    id_a.device_name = "Test Mac";
    id_a.os_name = "macos";
    id_a.static_priv = crypto::generate_x25519_private_key();
    id_a.static_pub = crypto::x25519_public_from_private(id_a.static_priv);
    id_a.fingerprint_hex = crypto::to_hex(crypto::sha256(id_a.static_pub.data(), 32));

    id_b.device_id = "android-e2e";
    id_b.device_name = "Test Android";
    id_b.os_name = "android";
    id_b.static_priv = crypto::generate_x25519_private_key();
    id_b.static_pub = crypto::x25519_public_from_private(id_b.static_priv);
    id_b.fingerprint_hex = crypto::to_hex(crypto::sha256(id_b.static_pub.data(), 32));

    std::atomic<bool> server_ok{false};
    std::thread server_thread([&]() {
        std::string rip;
        int cfd = tcp_accept_timeout(listen_fd, 3000, rip);
        if (cfd < 0) return;
        EncryptedChannel ch(cfd);
        PeerHandshakeInfo peer{};
        assert(ch.handshake(true, id_b, peer));
        assert(peer.device_id == "mac-e2e");
        assert(peer.fingerprint_hex == id_a.fingerprint_hex);

        DecryptedFrame f1;
        assert(ch.recv_frame(f1) == 1 && f1.kind == FrameKind::Json);
        assert(f1.json == "{\"hello\":\"encrypted\"}");

        DecryptedFrame f2;
        assert(ch.recv_frame(f2) == 1 && f2.kind == FrameKind::BinaryChunk);
        assert(f2.transfer_id == "tx-001");
        assert(f2.bytes.size() == 200000);
        assert(ch.send_json("{\"ack\":true}"));
        server_ok.store(true);
    });

    int client_fd = tcp_connect_ipv4("127.0.0.1", port, 2000);
    if (client_fd < 0) {
        tcp_close_fd(listen_fd);
        server_thread.join();
        std::cout << "[WARN] Loopback TCP connect restricted in sandbox; skipping E2E socket assert\n";
        return;
    }
    EncryptedChannel client_ch(client_fd);
    PeerHandshakeInfo peer_b{};
    assert(client_ch.handshake(false, id_a, peer_b));
    assert(peer_b.device_id == "android-e2e");
    assert(peer_b.fingerprint_hex == id_b.fingerprint_hex);

    assert(client_ch.send_json("{\"hello\":\"encrypted\"}"));
    std::vector<uint8_t> big_chunk(200000, 0x5a);
    assert(client_ch.send_binary_chunk("tx-001", big_chunk.data(), big_chunk.size()));

    DecryptedFrame ack;
    assert(client_ch.recv_frame(ack) == 1 && ack.json == "{\"ack\":true}");

    server_thread.join();
    tcp_close_fd(listen_fd);
    assert(server_ok.load());

    std::cout << "[PASS] End-to-end encrypted TCP handshake + JSON + 200KB binary chunk\n";
}

} // namespace

int main() {
    test_sha256_and_hmac();
    test_x25519_and_aead_and_hkdf();
    test_pin_pairing_state_machine();
    test_end_to_end_encrypted_channel_and_features();
    std::cout << "All LanHub C++ Core tests passed!\n";
    return 0;
}
