#include "crypto.hpp"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <random>

#if defined(_WIN32)
#include <windows.h>
#include <bcrypt.h>
#elif defined(__APPLE__) || defined(__ANDROID__) || defined(__FreeBSD__) || defined(__OpenBSD__)
#include <stdlib.h>
#else
#include <fcntl.h>
#include <unistd.h>
#endif

namespace lanhub::crypto {

namespace {

constexpr std::array<uint32_t, 64> kSha256K = {
    0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
    0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
    0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
    0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
    0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
    0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
    0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
    0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2
};

inline uint32_t rotr(uint32_t x, uint32_t n) {
    return (x >> n) | (x << (32U - n));
}

class Sha256Context {
public:
    Sha256Context() {
        state_ = {
            0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a,
            0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19
        };
    }

    void update(const uint8_t* data, size_t len) {
        total_bytes_ += len;
        size_t offset = 0;

        if (buf_len_ > 0) {
            size_t to_copy = std::min(len, 64 - buf_len_);
            std::memcpy(buf_.data() + buf_len_, data, to_copy);
            buf_len_ += to_copy;
            offset += to_copy;
            if (buf_len_ == 64) {
                process_block(buf_.data());
                buf_len_ = 0;
            }
        }

        while (offset + 64 <= len) {
            process_block(data + offset);
            offset += 64;
        }

        if (offset < len) {
            buf_len_ = len - offset;
            std::memcpy(buf_.data(), data + offset, buf_len_);
        }
    }

    Digest32 finish() {
        uint64_t bit_len = total_bytes_ * 8ULL;

        buf_[buf_len_++] = 0x80;
        if (buf_len_ > 56) {
            std::memset(buf_.data() + buf_len_, 0, 64 - buf_len_);
            process_block(buf_.data());
            buf_len_ = 0;
        }
        std::memset(buf_.data() + buf_len_, 0, 56 - buf_len_);

        for (int i = 0; i < 8; ++i) {
            buf_[56 + i] = static_cast<uint8_t>((bit_len >> (56 - i * 8)) & 0xffU);
        }
        process_block(buf_.data());

        Digest32 out{};
        for (size_t i = 0; i < 8; ++i) {
            out[i * 4 + 0] = static_cast<uint8_t>((state_[i] >> 24) & 0xffU);
            out[i * 4 + 1] = static_cast<uint8_t>((state_[i] >> 16) & 0xffU);
            out[i * 4 + 2] = static_cast<uint8_t>((state_[i] >> 8) & 0xffU);
            out[i * 4 + 3] = static_cast<uint8_t>(state_[i] & 0xffU);
        }
        return out;
    }

private:
    void process_block(const uint8_t block[64]) {
        uint32_t w[64]{};
        for (int i = 0; i < 16; ++i) {
            w[i] = (static_cast<uint32_t>(block[i * 4 + 0]) << 24) |
                   (static_cast<uint32_t>(block[i * 4 + 1]) << 16) |
                   (static_cast<uint32_t>(block[i * 4 + 2]) << 8) |
                   (static_cast<uint32_t>(block[i * 4 + 3]));
        }
        for (int i = 16; i < 64; ++i) {
            uint32_t s0 = rotr(w[i - 15], 7) ^ rotr(w[i - 15], 18) ^ (w[i - 15] >> 3);
            uint32_t s1 = rotr(w[i - 2], 17) ^ rotr(w[i - 2], 19) ^ (w[i - 2] >> 10);
            w[i] = w[i - 16] + s0 + w[i - 7] + s1;
        }

        uint32_t a = state_[0];
        uint32_t b = state_[1];
        uint32_t c = state_[2];
        uint32_t d = state_[3];
        uint32_t e = state_[4];
        uint32_t f = state_[5];
        uint32_t g = state_[6];
        uint32_t h = state_[7];

        for (int i = 0; i < 64; ++i) {
            uint32_t s1 = rotr(e, 6) ^ rotr(e, 11) ^ rotr(e, 25);
            uint32_t ch = (e & f) ^ ((~e) & g);
            uint32_t temp1 = h + s1 + ch + kSha256K[i] + w[i];
            uint32_t s0 = rotr(a, 2) ^ rotr(a, 13) ^ rotr(a, 22);
            uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
            uint32_t temp2 = s0 + maj;

            h = g;
            g = f;
            f = e;
            e = d + temp1;
            d = c;
            c = b;
            b = a;
            a = temp1 + temp2;
        }

        state_[0] += a;
        state_[1] += b;
        state_[2] += c;
        state_[3] += d;
        state_[4] += e;
        state_[5] += f;
        state_[6] += g;
        state_[7] += h;
    }

    std::array<uint32_t, 8> state_{};
    std::array<uint8_t, 64> buf_{};
    size_t buf_len_ = 0;
    uint64_t total_bytes_ = 0;
};

std::string build_pair_transcript(
    std::string_view role,
    std::string_view nonce_a,
    std::string_view nonce_b,
    std::string_view fp_a,
    std::string_view fp_b
) {
    std::string transcript;
    transcript.reserve(role.size() + nonce_a.size() + nonce_b.size() + fp_a.size() + fp_b.size() + 16);
    transcript.append("lanhub-v1|");
    transcript.append(role);
    transcript.push_back('|');
    transcript.append(nonce_a);
    transcript.push_back('|');
    transcript.append(nonce_b);
    transcript.push_back('|');
    transcript.append(fp_a);
    transcript.push_back('|');
    transcript.append(fp_b);
    return transcript;
}

} // namespace

Digest32 sha256(const uint8_t* data, size_t len) {
    Sha256Context ctx;
    if (len > 0 && data != nullptr) {
        ctx.update(data, len);
    }
    return ctx.finish();
}

Digest32 sha256(std::string_view data) {
    return sha256(reinterpret_cast<const uint8_t*>(data.data()), data.size());
}

Digest32 hmac_sha256(
    const uint8_t* key,
    size_t key_len,
    const uint8_t* msg,
    size_t msg_len
) {
    std::array<uint8_t, 64> block_key{};
    if (key_len > 64) {
        Digest32 hashed = sha256(key, key_len);
        std::memcpy(block_key.data(), hashed.data(), hashed.size());
    } else if (key_len > 0 && key != nullptr) {
        std::memcpy(block_key.data(), key, key_len);
    }

    std::array<uint8_t, 64> o_pad{};
    std::array<uint8_t, 64> i_pad{};
    for (size_t i = 0; i < 64; ++i) {
        o_pad[i] = static_cast<uint8_t>(block_key[i] ^ 0x5cU);
        i_pad[i] = static_cast<uint8_t>(block_key[i] ^ 0x36U);
    }

    Sha256Context inner;
    inner.update(i_pad.data(), i_pad.size());
    if (msg_len > 0 && msg != nullptr) {
        inner.update(msg, msg_len);
    }
    Digest32 inner_digest = inner.finish();

    Sha256Context outer;
    outer.update(o_pad.data(), o_pad.size());
    outer.update(inner_digest.data(), inner_digest.size());
    return outer.finish();
}

Digest32 hmac_sha256(std::string_view key, std::string_view msg) {
    return hmac_sha256(
        reinterpret_cast<const uint8_t*>(key.data()),
        key.size(),
        reinterpret_cast<const uint8_t*>(msg.data()),
        msg.size()
    );
}

std::string to_hex(const uint8_t* data, size_t len) {
    static constexpr char kHex[] = "0123456789abcdef";
    std::string out;
    out.resize(len * 2);
    for (size_t i = 0; i < len; ++i) {
        out[i * 2 + 0] = kHex[(data[i] >> 4) & 0x0fU];
        out[i * 2 + 1] = kHex[data[i] & 0x0fU];
    }
    return out;
}

std::string to_hex(const Digest32& digest) {
    return to_hex(digest.data(), digest.size());
}

bool constant_time_equal(std::string_view a, std::string_view b) {
    if (a.size() != b.size()) {
        return false;
    }
    uint8_t diff = 0;
    for (size_t i = 0; i < a.size(); ++i) {
        diff |= static_cast<uint8_t>(a[i] ^ b[i]);
    }
    return diff == 0;
}

void random_bytes(uint8_t* out, size_t len) {
    if (len == 0 || out == nullptr) {
        return;
    }
#if defined(_WIN32)
    if (BCryptGenRandom(nullptr, out, static_cast<ULONG>(len), BCRYPT_USE_SYSTEM_PREFERRED_RNG) == 0) {
        return;
    }
#elif defined(__APPLE__) || defined(__ANDROID__) || defined(__FreeBSD__) || defined(__OpenBSD__)
    arc4random_buf(out, len);
    return;
#else
    int fd = ::open("/dev/urandom", O_RDONLY);
    if (fd >= 0) {
        size_t filled = 0;
        while (filled < len) {
            ssize_t n = ::read(fd, out + filled, len - filled);
            if (n <= 0) {
                break;
            }
            filled += static_cast<size_t>(n);
        }
        ::close(fd);
        if (filled == len) {
            return;
        }
    }
#endif
    std::random_device rd;
    for (size_t i = 0; i < len; ++i) {
        out[i] = static_cast<uint8_t>(rd() & 0xffU);
    }
}

std::string generate_uuid_v4() {
    uint8_t bytes[16]{};
    random_bytes(bytes, sizeof(bytes));
    bytes[6] = static_cast<uint8_t>((bytes[6] & 0x0fU) | 0x40U);
    bytes[8] = static_cast<uint8_t>((bytes[8] & 0x3fU) | 0x80U);

    char buf[37]{};
    std::snprintf(
        buf,
        sizeof(buf),
        "%02x%02x%02x%02x-%02x%02x-%02x%02x-%02x%02x-%02x%02x%02x%02x%02x%02x",
        bytes[0], bytes[1], bytes[2], bytes[3],
        bytes[4], bytes[5], bytes[6], bytes[7],
        bytes[8], bytes[9], bytes[10], bytes[11],
        bytes[12], bytes[13], bytes[14], bytes[15]
    );
    return std::string(buf);
}

std::string generate_pin_6() {
    uint32_t value = 0;
    random_bytes(reinterpret_cast<uint8_t*>(&value), sizeof(value));
    uint32_t pin = value % 1000000U;
    char buf[7]{};
    std::snprintf(buf, sizeof(buf), "%06u", pin);
    return std::string(buf);
}

std::string generate_nonce_hex(size_t byte_len) {
    std::vector<uint8_t> bytes(byte_len);
    random_bytes(bytes.data(), bytes.size());
    return to_hex(bytes.data(), bytes.size());
}

std::string compute_pair_proof_a(
    std::string_view pin,
    std::string_view nonce_a,
    std::string_view nonce_b,
    std::string_view fp_a,
    std::string_view fp_b
) {
    auto msg = build_pair_transcript("pair-A", nonce_a, nonce_b, fp_a, fp_b);
    return to_hex(hmac_sha256(pin, msg));
}

std::string compute_pair_proof_b(
    std::string_view pin,
    std::string_view nonce_a,
    std::string_view nonce_b,
    std::string_view fp_a,
    std::string_view fp_b
) {
    auto msg = build_pair_transcript("pair-B", nonce_a, nonce_b, fp_a, fp_b);
    return to_hex(hmac_sha256(pin, msg));
}

PairingSession PairingSession::create(
    std::string peer_device_id,
    std::string nonce_a,
    std::string fp_a,
    std::string fp_b,
    std::chrono::seconds ttl
) {
    PairingSession s;
    s.session_id = generate_uuid_v4();
    s.peer_device_id = std::move(peer_device_id);
    s.nonce_a = std::move(nonce_a);
    s.nonce_b = generate_nonce_hex(16);
    s.fp_a = std::move(fp_a);
    s.fp_b = std::move(fp_b);
    s.pin = generate_pin_6();
    s.attempts = 0;
    s.max_attempts = 3;
    s.expires_at = std::chrono::steady_clock::now() + ttl;
    return s;
}

PairVerifyStatus PairingSession::verify_initiator_proof(
    std::string_view proof_a,
    std::chrono::steady_clock::time_point now
) {
    if (now > expires_at) {
        return PairVerifyStatus::Expired;
    }
    if (attempts >= max_attempts) {
        return PairVerifyStatus::TooManyAttempts;
    }
    ++attempts;

    const std::string expected = compute_pair_proof_a(pin, nonce_a, nonce_b, fp_a, fp_b);
    if (!constant_time_equal(expected, proof_a)) {
        return attempts >= max_attempts ? PairVerifyStatus::TooManyAttempts : PairVerifyStatus::InvalidProof;
    }
    return PairVerifyStatus::Ok;
}

std::string PairingSession::build_responder_proof() const {
    return compute_pair_proof_b(pin, nonce_a, nonce_b, fp_a, fp_b);
}

} // namespace lanhub::crypto
