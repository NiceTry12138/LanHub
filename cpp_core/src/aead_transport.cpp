#include "aead_transport.hpp"
#include "json_util.hpp"

#include <algorithm>
#include <chrono>
#include <cstring>

#if defined(_WIN32)
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <cerrno>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>
#endif

namespace lanhub::crypto {

namespace {

/* ---------------- RFC 7748 X25519 (16x16-bit signed limbs, portable across 32/64-bit) ---------------- */
using gf = int64_t[16];

inline void car25519(gf o) {
    for (int i = 0; i < 16; ++i) {
        o[i] += (1LL << 16);
        int64_t c = o[i] >> 16;
        o[(i + 1) * (i < 15)] += c - 1 + 37 * (c - 1) * (i == 15);
        o[i] -= c << 16;
    }
}

inline void sel25519(gf p, gf q, int b) {
    int64_t c = ~(static_cast<int64_t>(b) - 1);
    for (int i = 0; i < 16; ++i) {
        int64_t t = c & (p[i] ^ q[i]);
        p[i] ^= t;
        q[i] ^= t;
    }
}

inline void pack25519(uint8_t o[32], const gf n) {
    gf m, t;
    for (int i = 0; i < 16; ++i) t[i] = n[i];
    car25519(t);
    car25519(t);
    car25519(t);
    for (int j = 0; j < 2; ++j) {
        m[0] = t[0] - 0xffed;
        for (int i = 1; i < 15; ++i) {
            m[i] = t[i] - 0xffff - ((m[i - 1] >> 16) & 1);
            m[i - 1] &= 0xffff;
        }
        m[15] = t[15] - 0x7fff - ((m[14] >> 16) & 1);
        int b = static_cast<int>((m[15] >> 16) & 1);
        m[14] &= 0xffff;
        sel25519(t, m, 1 - b);
    }
    for (int i = 0; i < 16; ++i) {
        o[2 * i] = static_cast<uint8_t>(t[i] & 0xff);
        o[2 * i + 1] = static_cast<uint8_t>((t[i] >> 8) & 0xff);
    }
}

inline void unpack25519(gf o, const uint8_t n[32]) {
    for (int i = 0; i < 16; ++i) {
        o[i] = static_cast<int64_t>(n[2 * i]) + (static_cast<int64_t>(n[2 * i + 1]) << 8);
    }
    o[15] &= 0x7fff;
}

inline void gf_add(gf o, const gf a, const gf b) {
    for (int i = 0; i < 16; ++i) o[i] = a[i] + b[i];
}

inline void gf_sub(gf o, const gf a, const gf b) {
    for (int i = 0; i < 16; ++i) o[i] = a[i] - b[i];
}

inline void gf_mul(gf o, const gf a, const gf b) {
    int64_t t[31]{};
    for (int i = 0; i < 16; ++i) {
        for (int j = 0; j < 16; ++j) {
            t[i + j] += a[i] * b[j];
        }
    }
    for (int i = 0; i < 15; ++i) {
        t[i] += 38 * t[i + 16];
    }
    for (int i = 0; i < 16; ++i) {
        o[i] = t[i];
    }
    car25519(o);
    car25519(o);
}

inline void gf_sqr(gf o, const gf a) {
    gf_mul(o, a, a);
}

inline void inv25519(gf o, const gf i) {
    gf c;
    for (int a = 0; a < 16; ++a) c[a] = i[a];
    for (int a = 253; a >= 0; --a) {
        gf_sqr(c, c);
        if (a != 2 && a != 4) {
            gf_mul(c, c, i);
        }
    }
    for (int a = 0; a < 16; ++a) o[a] = c[a];
}

/* ---------------- RFC 8439 ChaCha20 ---------------- */
inline uint32_t load32_le(const uint8_t* p) {
    return static_cast<uint32_t>(p[0]) |
           (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) |
           (static_cast<uint32_t>(p[3]) << 24);
}

inline void store32_le(uint8_t* p, uint32_t v) {
    p[0] = static_cast<uint8_t>(v & 0xffU);
    p[1] = static_cast<uint8_t>((v >> 8) & 0xffU);
    p[2] = static_cast<uint8_t>((v >> 16) & 0xffU);
    p[3] = static_cast<uint8_t>((v >> 24) & 0xffU);
}

inline void store64_le(uint8_t* p, uint64_t v) {
    store32_le(p, static_cast<uint32_t>(v & 0xffffffffULL));
    store32_le(p + 4, static_cast<uint32_t>((v >> 32) & 0xffffffffULL));
}

inline uint32_t rotl32(uint32_t v, int n) {
    return (v << n) | (v >> (32 - n));
}

inline void quarter_round(uint32_t& a, uint32_t& b, uint32_t& c, uint32_t& d) {
    a += b; d ^= a; d = rotl32(d, 16);
    c += d; b ^= c; b = rotl32(b, 12);
    a += b; d ^= a; d = rotl32(d, 8);
    c += d; b ^= c; b = rotl32(b, 7);
}

void chacha20_block(const Key32& key, uint32_t counter, const Nonce12& nonce, uint8_t out[64]) {
    uint32_t state[16] = {
        0x61707865, 0x3320646e, 0x79622d32, 0x6b206574,
        load32_le(key.data() + 0),  load32_le(key.data() + 4),
        load32_le(key.data() + 8),  load32_le(key.data() + 12),
        load32_le(key.data() + 16), load32_le(key.data() + 20),
        load32_le(key.data() + 24), load32_le(key.data() + 28),
        counter,
        load32_le(nonce.data() + 0), load32_le(nonce.data() + 4), load32_le(nonce.data() + 8)
    };
    uint32_t x[16];
    std::memcpy(x, state, sizeof(x));

    for (int i = 0; i < 10; ++i) {
        quarter_round(x[0], x[4], x[8],  x[12]);
        quarter_round(x[1], x[5], x[9],  x[13]);
        quarter_round(x[2], x[6], x[10], x[14]);
        quarter_round(x[3], x[7], x[11], x[15]);
        quarter_round(x[0], x[5], x[10], x[15]);
        quarter_round(x[1], x[6], x[11], x[12]);
        quarter_round(x[2], x[7], x[8],  x[13]);
        quarter_round(x[3], x[4], x[9],  x[14]);
    }

    for (int i = 0; i < 16; ++i) {
        store32_le(out + i * 4, x[i] + state[i]);
    }
}

void chacha20_xor(
    const Key32& key,
    uint32_t counter,
    const Nonce12& nonce,
    const uint8_t* in,
    uint8_t* out,
    size_t len
) {
    uint8_t keystream[64];
    size_t offset = 0;
    while (offset < len) {
        chacha20_block(key, counter++, nonce, keystream);
        size_t chunk = std::min<size_t>(64, len - offset);
        for (size_t i = 0; i < chunk; ++i) {
            out[offset + i] = static_cast<uint8_t>(in[offset + i] ^ keystream[i]);
        }
        offset += chunk;
    }
}

/* ---------------- RFC 8439 Poly1305 (5x26-bit limbs) ---------------- */
class Poly1305 {
public:
    explicit Poly1305(const uint8_t key[32]) {
        r0_ = (load32_le(key + 0)) & 0x3ffffffU;
        r1_ = (load32_le(key + 3) >> 2) & 0x3ffff03U;
        r2_ = (load32_le(key + 6) >> 4) & 0x3ffc0ffU;
        r3_ = (load32_le(key + 9) >> 6) & 0x3f03fffU;
        r4_ = (load32_le(key + 12) >> 8) & 0x00fffffU;

        s1_ = r1_ * 5U;
        s2_ = r2_ * 5U;
        s3_ = r3_ * 5U;
        s4_ = r4_ * 5U;

        pad0_ = load32_le(key + 16);
        pad1_ = load32_le(key + 20);
        pad2_ = load32_le(key + 24);
        pad3_ = load32_le(key + 28);
    }

    void update(const uint8_t* data, size_t len) {
        size_t offset = 0;
        if (leftover_ > 0) {
            size_t want = std::min<size_t>(16 - leftover_, len);
            std::memcpy(buf_ + leftover_, data, want);
            leftover_ += want;
            offset += want;
            if (leftover_ == 16) {
                block(buf_, false);
                leftover_ = 0;
            }
        }
        while (offset + 16 <= len) {
            block(data + offset, false);
            offset += 16;
        }
        if (offset < len) {
            leftover_ = len - offset;
            std::memcpy(buf_, data + offset, leftover_);
        }
    }

    void pad16(size_t current_len) {
        size_t rem = current_len % 16;
        if (rem != 0) {
            static constexpr uint8_t kZeros[16]{};
            update(kZeros, 16 - rem);
        }
    }

    Tag16 finish() {
        if (leftover_ > 0) {
            buf_[leftover_++] = 1;
            while (leftover_ < 16) buf_[leftover_++] = 0;
            block(buf_, true);
            leftover_ = 0;
        }

        uint32_t h0 = h0_, h1 = h1_, h2 = h2_, h3 = h3_, h4 = h4_;
        uint32_t c;
        c = h1 >> 26; h1 &= 0x3ffffffU; h2 += c;
        c = h2 >> 26; h2 &= 0x3ffffffU; h3 += c;
        c = h3 >> 26; h3 &= 0x3ffffffU; h4 += c;
        c = h4 >> 26; h4 &= 0x3ffffffU; h0 += c * 5U;
        c = h0 >> 26; h0 &= 0x3ffffffU; h1 += c;

        uint32_t g0 = h0 + 5U; c = g0 >> 26; g0 &= 0x3ffffffU;
        uint32_t g1 = h1 + c;  c = g1 >> 26; g1 &= 0x3ffffffU;
        uint32_t g2 = h2 + c;  c = g2 >> 26; g2 &= 0x3ffffffU;
        uint32_t g3 = h3 + c;  c = g3 >> 26; g3 &= 0x3ffffffU;
        uint32_t g4 = h4 + c - (1U << 26);

        uint32_t mask = (g4 >> 31) - 1U;
        g0 &= mask; g1 &= mask; g2 &= mask; g3 &= mask; g4 &= mask;
        mask = ~mask;
        h0 = (h0 & mask) | g0;
        h1 = (h1 & mask) | g1;
        h2 = (h2 & mask) | g2;
        h3 = (h3 & mask) | g3;
        h4 = (h4 & mask) | g4;

        h0 = ((h0) | (h1 << 26)) & 0xffffffffU;
        h1 = ((h1 >> 6) | (h2 << 20)) & 0xffffffffU;
        h2 = ((h2 >> 12) | (h3 << 14)) & 0xffffffffU;
        h3 = ((h3 >> 18) | (h4 << 8)) & 0xffffffffU;

        uint64_t f;
        f = static_cast<uint64_t>(h0) + pad0_;               h0 = static_cast<uint32_t>(f);
        f = static_cast<uint64_t>(h1) + pad1_ + (f >> 32);   h1 = static_cast<uint32_t>(f);
        f = static_cast<uint64_t>(h2) + pad2_ + (f >> 32);   h2 = static_cast<uint32_t>(f);
        f = static_cast<uint64_t>(h3) + pad3_ + (f >> 32);   h3 = static_cast<uint32_t>(f);

        Tag16 tag{};
        store32_le(tag.data() + 0, h0);
        store32_le(tag.data() + 4, h1);
        store32_le(tag.data() + 8, h2);
        store32_le(tag.data() + 12, h3);
        return tag;
    }

private:
    void block(const uint8_t m[16], bool is_final) {
        const uint32_t hibit = is_final ? 0U : (1U << 24);
        h0_ += (load32_le(m + 0)) & 0x3ffffffU;
        h1_ += (load32_le(m + 3) >> 2) & 0x3ffffffU;
        h2_ += (load32_le(m + 6) >> 4) & 0x3ffffffU;
        h3_ += (load32_le(m + 9) >> 6) & 0x3ffffffU;
        h4_ += (load32_le(m + 12) >> 8) | hibit;

        uint64_t d0 = static_cast<uint64_t>(h0_) * r0_ + static_cast<uint64_t>(h1_) * s4_ +
                      static_cast<uint64_t>(h2_) * s3_ + static_cast<uint64_t>(h3_) * s2_ +
                      static_cast<uint64_t>(h4_) * s1_;
        uint64_t d1 = static_cast<uint64_t>(h0_) * r1_ + static_cast<uint64_t>(h1_) * r0_ +
                      static_cast<uint64_t>(h2_) * s4_ + static_cast<uint64_t>(h3_) * s3_ +
                      static_cast<uint64_t>(h4_) * s2_;
        uint64_t d2 = static_cast<uint64_t>(h0_) * r2_ + static_cast<uint64_t>(h1_) * r1_ +
                      static_cast<uint64_t>(h2_) * r0_ + static_cast<uint64_t>(h3_) * s4_ +
                      static_cast<uint64_t>(h4_) * s3_;
        uint64_t d3 = static_cast<uint64_t>(h0_) * r3_ + static_cast<uint64_t>(h1_) * r2_ +
                      static_cast<uint64_t>(h2_) * r1_ + static_cast<uint64_t>(h3_) * r0_ +
                      static_cast<uint64_t>(h4_) * s4_;
        uint64_t d4 = static_cast<uint64_t>(h0_) * r4_ + static_cast<uint64_t>(h1_) * r3_ +
                      static_cast<uint64_t>(h2_) * r2_ + static_cast<uint64_t>(h3_) * r1_ +
                      static_cast<uint64_t>(h4_) * r0_;

        uint32_t c;
        c = static_cast<uint32_t>(d0 >> 26); h0_ = static_cast<uint32_t>(d0) & 0x3ffffffU; d1 += c;
        c = static_cast<uint32_t>(d1 >> 26); h1_ = static_cast<uint32_t>(d1) & 0x3ffffffU; d2 += c;
        c = static_cast<uint32_t>(d2 >> 26); h2_ = static_cast<uint32_t>(d2) & 0x3ffffffU; d3 += c;
        c = static_cast<uint32_t>(d3 >> 26); h3_ = static_cast<uint32_t>(d3) & 0x3ffffffU; d4 += c;
        c = static_cast<uint32_t>(d4 >> 26); h4_ = static_cast<uint32_t>(d4) & 0x3ffffffU; h0_ += c * 5U;
        c = h0_ >> 26; h0_ &= 0x3ffffffU; h1_ += c;
    }

    uint32_t r0_ = 0, r1_ = 0, r2_ = 0, r3_ = 0, r4_ = 0;
    uint32_t s1_ = 0, s2_ = 0, s3_ = 0, s4_ = 0;
    uint32_t pad0_ = 0, pad1_ = 0, pad2_ = 0, pad3_ = 0;
    uint32_t h0_ = 0, h1_ = 0, h2_ = 0, h3_ = 0, h4_ = 0;
    uint8_t buf_[16]{};
    size_t leftover_ = 0;
};

Tag16 compute_aead_tag(
    const Key32& key,
    const Nonce12& nonce,
    const uint8_t* aad,
    size_t aad_len,
    const uint8_t* ciphertext,
    size_t ct_len
) {
    uint8_t poly_key[64];
    chacha20_block(key, 0, nonce, poly_key);
    Poly1305 poly(poly_key);
    if (aad_len > 0 && aad != nullptr) {
        poly.update(aad, aad_len);
        poly.pad16(aad_len);
    }
    if (ct_len > 0 && ciphertext != nullptr) {
        poly.update(ciphertext, ct_len);
        poly.pad16(ct_len);
    }
    uint8_t lens[16];
    store64_le(lens, static_cast<uint64_t>(aad_len));
    store64_le(lens + 8, static_cast<uint64_t>(ct_len));
    poly.update(lens, 16);
    return poly.finish();
}

int hex_nibble(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

} // namespace

Key32 x25519(const Key32& scalar, const Key32& u_coord) {
    uint8_t z[32];
    std::memcpy(z, scalar.data(), 32);
    z[0] &= 248;
    z[31] &= 127;
    z[31] |= 64;

    gf x{}, a{}, b{}, c{}, d{}, e{}, f{};
    static const gf k121665 = {0xdb41, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0};

    unpack25519(x, u_coord.data());
    for (int i = 0; i < 16; ++i) {
        b[i] = x[i];
        d[i] = a[i] = c[i] = 0;
    }
    a[0] = d[0] = 1;

    for (int i = 254; i >= 0; --i) {
        int r = (z[i >> 3] >> (i & 7)) & 1;
        sel25519(a, b, r);
        sel25519(c, d, r);
        gf_add(e, a, c);
        gf_sub(a, a, c);
        gf_add(c, b, d);
        gf_sub(b, b, d);
        gf_sqr(d, e);
        gf_sqr(f, a);
        gf_mul(a, c, a);
        gf_mul(c, b, e);
        gf_add(e, a, c);
        gf_sub(a, a, c);
        gf_sqr(b, a);
        gf_sub(c, d, f);
        gf_mul(a, c, k121665);
        gf_add(a, a, d);
        gf_mul(c, c, a);
        gf_mul(a, d, f);
        gf_mul(d, b, x);
        gf_sqr(b, e);
        sel25519(a, b, r);
        sel25519(c, d, r);
    }

    inv25519(c, c);
    gf_mul(a, a, c);

    Key32 out{};
    pack25519(out.data(), a);
    return out;
}

Key32 x25519_public_from_private(const Key32& priv) {
    Key32 base{};
    base[0] = 9;
    return x25519(priv, base);
}

Key32 generate_x25519_private_key() {
    Key32 k{};
    random_bytes(k.data(), k.size());
    k[0] &= 248;
    k[31] &= 127;
    k[31] |= 64;
    return k;
}

Digest32 hkdf_extract(const uint8_t* salt, size_t salt_len, const uint8_t* ikm, size_t ikm_len) {
    static constexpr uint8_t kZeroSalt[32]{};
    if (salt == nullptr || salt_len == 0) {
        return hmac_sha256(kZeroSalt, sizeof(kZeroSalt), ikm, ikm_len);
    }
    return hmac_sha256(salt, salt_len, ikm, ikm_len);
}

std::vector<uint8_t> hkdf_expand(const Digest32& prk, std::string_view info, size_t out_len) {
    std::vector<uint8_t> out;
    out.reserve(out_len);
    std::vector<uint8_t> t_prev;
    uint8_t counter = 1;
    while (out.size() < out_len) {
        std::vector<uint8_t> msg;
        msg.reserve(t_prev.size() + info.size() + 1);
        msg.insert(msg.end(), t_prev.begin(), t_prev.end());
        msg.insert(msg.end(), info.begin(), info.end());
        msg.push_back(counter++);
        Digest32 block = hmac_sha256(prk.data(), prk.size(), msg.data(), msg.size());
        t_prev.assign(block.begin(), block.end());
        size_t take = std::min(block.size(), out_len - out.size());
        out.insert(out.end(), block.begin(), block.begin() + static_cast<ptrdiff_t>(take));
    }
    return out;
}

std::vector<uint8_t> chacha20_poly1305_encrypt(
    const Key32& key,
    const Nonce12& nonce,
    const uint8_t* aad,
    size_t aad_len,
    const uint8_t* plaintext,
    size_t plaintext_len
) {
    std::vector<uint8_t> out(plaintext_len + 16);
    if (plaintext_len > 0 && plaintext != nullptr) {
        chacha20_xor(key, 1, nonce, plaintext, out.data(), plaintext_len);
    }
    Tag16 tag = compute_aead_tag(key, nonce, aad, aad_len, out.data(), plaintext_len);
    std::memcpy(out.data() + plaintext_len, tag.data(), 16);
    return out;
}

bool chacha20_poly1305_decrypt(
    const Key32& key,
    const Nonce12& nonce,
    const uint8_t* aad,
    size_t aad_len,
    const uint8_t* ciphertext_and_tag,
    size_t total_len,
    std::vector<uint8_t>& out_plaintext
) {
    if (total_len < 16 || ciphertext_and_tag == nullptr) {
        return false;
    }
    const size_t ct_len = total_len - 16;
    Tag16 expected = compute_aead_tag(key, nonce, aad, aad_len, ciphertext_and_tag, ct_len);

    uint8_t diff = 0;
    for (size_t i = 0; i < 16; ++i) {
        diff |= static_cast<uint8_t>(expected[i] ^ ciphertext_and_tag[ct_len + i]);
    }
    if (diff != 0) {
        return false;
    }

    out_plaintext.resize(ct_len);
    if (ct_len > 0) {
        chacha20_xor(key, 1, nonce, ciphertext_and_tag, out_plaintext.data(), ct_len);
    }
    return true;
}

bool from_hex_32(std::string_view hex, Key32& out) {
    if (hex.size() != 64) {
        return false;
    }
    for (size_t i = 0; i < 32; ++i) {
        int hi = hex_nibble(hex[i * 2]);
        int lo = hex_nibble(hex[i * 2 + 1]);
        if (hi < 0 || lo < 0) {
            return false;
        }
        out[i] = static_cast<uint8_t>((hi << 4) | lo);
    }
    return true;
}

} // namespace lanhub::crypto

namespace lanhub {

namespace {

constexpr const char* kFrameAad = "lanhub-v1-frame";
constexpr size_t kMaxHelloBytes = 4096;
constexpr size_t kMaxFrameBytes = 16 * 1024 * 1024;

void configure_common_tcp_opts(int fd) {
    int nodelay = 1;
    ::setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&nodelay), sizeof(nodelay));
#if defined(SO_NOSIGPIPE)
    int nosig = 1;
    ::setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &nosig, sizeof(nosig));
#endif
}

void set_socket_timeout(int fd, int timeout_ms) {
#if defined(_WIN32)
    DWORD tv = static_cast<DWORD>(timeout_ms);
    ::setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&tv), sizeof(tv));
    ::setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&tv), sizeof(tv));
#else
    struct timeval tv{};
    tv.tv_sec = timeout_ms / 1000;
    tv.tv_usec = (timeout_ms % 1000) * 1000;
    ::setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    ::setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
#endif
}

bool is_timeout_error() {
#if defined(_WIN32)
    int err = WSAGetLastError();
    return err == WSAETIMEDOUT || err == WSAEWOULDBLOCK;
#else
    return errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR;
#endif
}

crypto::Nonce12 make_counter_nonce(uint64_t counter) {
    crypto::Nonce12 n{};
    for (int i = 0; i < 8; ++i) {
        n[4 + i] = static_cast<uint8_t>((counter >> (i * 8)) & 0xffU);
    }
    return n;
}

} // namespace

void tcp_close_fd(int fd) {
    if (fd < 0) return;
#if defined(_WIN32)
    ::shutdown(fd, SD_BOTH);
    ::closesocket(fd);
#else
    ::shutdown(fd, SHUT_RDWR);
    ::close(fd);
#endif
}

int tcp_listen_ipv4(uint16_t preferred_port, uint16_t& out_bound_port) {
#if defined(_WIN32)
    WSADATA wsa{};
    WSAStartup(MAKEWORD(2, 2), &wsa);
#endif
    uint16_t base = preferred_port == 0 ? 53317 : preferred_port;
    for (uint16_t offset = 0; offset < 20; ++offset) {
        uint16_t candidate = static_cast<uint16_t>(base + offset);
        int fd = static_cast<int>(::socket(AF_INET, SOCK_STREAM, 0));
        if (fd < 0) return -1;

        int yes = 1;
        ::setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&yes), sizeof(yes));

        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = htonl(INADDR_ANY);
        addr.sin_port = htons(candidate);

        if (::bind(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0 &&
            ::listen(fd, 16) == 0) {
            out_bound_port = candidate;
            return fd;
        }
        tcp_close_fd(fd);
    }
    return -1;
}

int tcp_accept_timeout(int listen_fd, int timeout_ms, std::string& out_peer_ip) {
    if (listen_fd < 0) return -1;
    fd_set rfds;
    FD_ZERO(&rfds);
    FD_SET(listen_fd, &rfds);

    struct timeval tv{};
    tv.tv_sec = timeout_ms / 1000;
    tv.tv_usec = (timeout_ms % 1000) * 1000;

    int sel = ::select(listen_fd + 1, &rfds, nullptr, nullptr, &tv);
    if (sel == 0) return -2;
    if (sel < 0) {
        return is_timeout_error() ? -2 : -1;
    }

    sockaddr_in peer_addr{};
#if defined(_WIN32)
    int len = sizeof(peer_addr);
    int client_fd = static_cast<int>(::accept(listen_fd, reinterpret_cast<sockaddr*>(&peer_addr), &len));
#else
    socklen_t len = sizeof(peer_addr);
    int client_fd = static_cast<int>(::accept(listen_fd, reinterpret_cast<sockaddr*>(&peer_addr), &len));
#endif
    if (client_fd < 0) return -2;

    char ip_buf[INET_ADDRSTRLEN]{};
    ::inet_ntop(AF_INET, &peer_addr.sin_addr, ip_buf, sizeof(ip_buf));
    out_peer_ip = ip_buf;
    configure_common_tcp_opts(client_fd);
    return client_fd;
}

int tcp_connect_ipv4(const std::string& ip, uint16_t port, int timeout_ms) {
#if defined(_WIN32)
    WSADATA wsa{};
    WSAStartup(MAKEWORD(2, 2), &wsa);
#endif
    int fd = static_cast<int>(::socket(AF_INET, SOCK_STREAM, 0));
    if (fd < 0) return -1;

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    if (::inet_pton(AF_INET, ip.c_str(), &addr.sin_addr) != 1) {
        tcp_close_fd(fd);
        return -1;
    }

#if !defined(_WIN32)
    int flags = ::fcntl(fd, F_GETFL, 0);
    if (flags >= 0) ::fcntl(fd, F_SETFL, flags | O_NONBLOCK);
#else
    u_long nonblock = 1;
    ::ioctlsocket(fd, FIONBIO, &nonblock);
#endif

    int rc = ::connect(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr));
    if (rc < 0) {
#if defined(_WIN32)
        bool in_progress = (WSAGetLastError() == WSAEWOULDBLOCK);
#else
        bool in_progress = (errno == EINPROGRESS);
#endif
        if (!in_progress) {
            tcp_close_fd(fd);
            return -1;
        }
        fd_set wfds;
        FD_ZERO(&wfds);
        FD_SET(fd, &wfds);
        struct timeval tv{};
        tv.tv_sec = timeout_ms / 1000;
        tv.tv_usec = (timeout_ms % 1000) * 1000;
        int sel = ::select(fd + 1, nullptr, &wfds, nullptr, &tv);
        if (sel <= 0) {
            tcp_close_fd(fd);
            return -1;
        }
        int so_err = 0;
#if defined(_WIN32)
        int optlen = sizeof(so_err);
        ::getsockopt(fd, SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&so_err), &optlen);
#else
        socklen_t optlen = sizeof(so_err);
        ::getsockopt(fd, SOL_SOCKET, SO_ERROR, &so_err, &optlen);
#endif
        if (so_err != 0) {
            tcp_close_fd(fd);
            return -1;
        }
    }

#if !defined(_WIN32)
    if (flags >= 0) ::fcntl(fd, F_SETFL, flags);
#else
    nonblock = 0;
    ::ioctlsocket(fd, FIONBIO, &nonblock);
#endif

    configure_common_tcp_opts(fd);
    return fd;
}

int tcp_connect_host(const std::string& host, uint16_t port, int timeout_ms) {
    if (host.empty() || port == 0) return -1;
#if defined(_WIN32)
    WSADATA wsa{};
    WSAStartup(MAKEWORD(2, 2), &wsa);
#endif
    struct addrinfo hints{};
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;

    std::string port_str = std::to_string(port);
    struct addrinfo* res = nullptr;
    if (::getaddrinfo(host.c_str(), port_str.c_str(), &hints, &res) != 0 || res == nullptr) {
        return -1;
    }

    int connected_fd = -1;
    for (struct addrinfo* rp = res; rp != nullptr; rp = rp->ai_next) {
        int fd = static_cast<int>(::socket(rp->ai_family, rp->ai_socktype, rp->ai_protocol));
        if (fd < 0) continue;

#if !defined(_WIN32)
        int flags = ::fcntl(fd, F_GETFL, 0);
        if (flags >= 0) ::fcntl(fd, F_SETFL, flags | O_NONBLOCK);
#else
        u_long nonblock = 1;
        ::ioctlsocket(fd, FIONBIO, &nonblock);
#endif

        int rc = ::connect(fd, rp->ai_addr, static_cast<int>(rp->ai_addrlen));
        bool ok = (rc == 0);
        if (!ok) {
#if defined(_WIN32)
            bool in_progress = (WSAGetLastError() == WSAEWOULDBLOCK);
#else
            bool in_progress = (errno == EINPROGRESS);
#endif
            if (in_progress) {
                fd_set wfds;
                FD_ZERO(&wfds);
                FD_SET(fd, &wfds);
                struct timeval tv{};
                tv.tv_sec = timeout_ms / 1000;
                tv.tv_usec = (timeout_ms % 1000) * 1000;
                if (::select(fd + 1, nullptr, &wfds, nullptr, &tv) > 0) {
                    int so_err = 0;
#if defined(_WIN32)
                    int optlen = sizeof(so_err);
                    ::getsockopt(fd, SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&so_err), &optlen);
#else
                    socklen_t optlen = sizeof(so_err);
                    ::getsockopt(fd, SOL_SOCKET, SO_ERROR, &so_err, &optlen);
#endif
                    ok = (so_err == 0);
                }
            }
        }

        if (!ok) {
            tcp_close_fd(fd);
            continue;
        }

#if !defined(_WIN32)
        if (flags >= 0) ::fcntl(fd, F_SETFL, flags);
#else
        nonblock = 0;
        ::ioctlsocket(fd, FIONBIO, &nonblock);
#endif
        configure_common_tcp_opts(fd);
        connected_fd = fd;
        break;
    }

    ::freeaddrinfo(res);
    return connected_fd;
}

bool tcp_send_line(int fd, std::string_view line) {
    if (fd < 0) return false;
    std::string framed(line);
    if (framed.empty() || framed.back() != '\n') framed.push_back('\n');
    size_t sent = 0;
    while (sent < framed.size()) {
#if defined(_WIN32)
        int n = ::send(fd, framed.data() + sent, static_cast<int>(framed.size() - sent), 0);
#else
        ssize_t n = ::send(fd, framed.data() + sent, framed.size() - sent, 0);
#endif
        if (n <= 0) return false;
        sent += static_cast<size_t>(n);
    }
    return true;
}

int tcp_recv_line_timeout(int fd, std::string& out_line, int timeout_ms, size_t max_len) {
    out_line.clear();
    if (fd < 0) return -1;
    auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
    while (out_line.size() < max_len) {
        auto now = std::chrono::steady_clock::now();
        int rem_ms = static_cast<int>(std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now).count());
        if (rem_ms <= 0) return 0;

        fd_set rfds;
        FD_ZERO(&rfds);
        FD_SET(fd, &rfds);
        struct timeval tv{};
        tv.tv_sec = rem_ms / 1000;
        tv.tv_usec = (rem_ms % 1000) * 1000;
        int sel = ::select(fd + 1, &rfds, nullptr, nullptr, &tv);
        if (sel == 0) return 0;
        if (sel < 0) return -1;

        char ch = 0;
#if defined(_WIN32)
        int n = ::recv(fd, &ch, 1, 0);
#else
        ssize_t n = ::recv(fd, &ch, 1, 0);
#endif
        if (n <= 0) return -1;
        if (ch == '\n') {
            if (!out_line.empty() && out_line.back() == '\r') out_line.pop_back();
            return 1;
        }
        out_line.push_back(ch);
    }
    return -1;
}

EncryptedChannel::EncryptedChannel(int sock_fd) : sock_fd_(sock_fd) {}

EncryptedChannel::~EncryptedChannel() {
    close();
}

bool EncryptedChannel::is_open() const {
    return sock_fd_ >= 0;
}

void EncryptedChannel::close() {
    std::lock_guard<std::mutex> lock(send_mutex_);
    if (sock_fd_ >= 0) {
        tcp_close_fd(sock_fd_);
        sock_fd_ = -1;
    }
}

bool EncryptedChannel::send_raw_frame(const uint8_t* data, size_t len) {
    if (sock_fd_ < 0 || len > kMaxFrameBytes) return false;

    uint8_t header[4] = {
        static_cast<uint8_t>((len >> 24) & 0xffU),
        static_cast<uint8_t>((len >> 16) & 0xffU),
        static_cast<uint8_t>((len >> 8) & 0xffU),
        static_cast<uint8_t>(len & 0xffU)
    };

    auto send_all = [&](const uint8_t* buf, size_t total) -> bool {
        size_t sent = 0;
        while (sent < total) {
#if defined(_WIN32)
            int n = ::send(sock_fd_, reinterpret_cast<const char*>(buf + sent), static_cast<int>(total - sent), 0);
#elif defined(MSG_NOSIGNAL)
            ssize_t n = ::send(sock_fd_, buf + sent, total - sent, MSG_NOSIGNAL);
#else
            ssize_t n = ::send(sock_fd_, buf + sent, total - sent, 0);
#endif
            if (n <= 0) return false;
            sent += static_cast<size_t>(n);
        }
        return true;
    };

    return send_all(header, 4) && (len == 0 || send_all(data, len));
}

int EncryptedChannel::recv_raw_frame(std::vector<uint8_t>& out, size_t max_len) {
    if (sock_fd_ < 0) return -1;

    uint8_t header[4]{};
    size_t got = 0;
    while (got < 4) {
#if defined(_WIN32)
        int n = ::recv(sock_fd_, reinterpret_cast<char*>(header + got), static_cast<int>(4 - got), 0);
#else
        ssize_t n = ::recv(sock_fd_, header + got, 4 - got, 0);
#endif
        if (n < 0) {
            if (is_timeout_error()) {
                if (got == 0) return 0;
                continue;
            }
            return -1;
        }
        if (n == 0) return -1;
        got += static_cast<size_t>(n);
    }

    uint32_t len = (static_cast<uint32_t>(header[0]) << 24) |
                   (static_cast<uint32_t>(header[1]) << 16) |
                   (static_cast<uint32_t>(header[2]) << 8) |
                   static_cast<uint32_t>(header[3]);
    if (len == 0 || len > max_len) return -1;

    out.resize(len);
    size_t read_total = 0;
    while (read_total < len) {
#if defined(_WIN32)
        int n = ::recv(sock_fd_, reinterpret_cast<char*>(out.data() + read_total), static_cast<int>(len - read_total), 0);
#else
        ssize_t n = ::recv(sock_fd_, out.data() + read_total, len - read_total, 0);
#endif
        if (n < 0) {
            if (is_timeout_error()) continue;
            return -1;
        }
        if (n == 0) return -1;
        read_total += static_cast<size_t>(n);
    }
    return 1;
}

bool EncryptedChannel::handshake(bool is_server, const HandshakeIdentity& local_id, PeerHandshakeInfo& out_peer) {
    if (sock_fd_ < 0) return false;
    set_socket_timeout(sock_fd_, 4000);

    const crypto::Key32 eph_priv = crypto::generate_x25519_private_key();
    const crypto::Key32 eph_pub = crypto::x25519_public_from_private(eph_priv);
    const std::string local_nonce = crypto::generate_nonce_hex(16);

    std::string hello;
    hello.reserve(320);
    hello.append("{\"proto\":\"lanhub-enc\",\"ver\":1,\"id\":");
    hello.append(json::quote(local_id.device_id));
    hello.append(",\"name\":");
    hello.append(json::quote(local_id.device_name));
    hello.append(",\"os\":");
    hello.append(json::quote(local_id.os_name));
    hello.append(",\"static_pub\":");
    hello.append(json::quote(crypto::to_hex(local_id.static_pub.data(), 32)));
    hello.append(",\"eph_pub\":");
    hello.append(json::quote(crypto::to_hex(eph_pub.data(), 32)));
    hello.append(",\"nonce\":");
    hello.append(json::quote(local_nonce));
    hello.push_back('}');

    std::vector<uint8_t> peer_raw;
    if (is_server) {
        if (recv_raw_frame(peer_raw, kMaxHelloBytes) != 1) return false;
        if (!send_raw_frame(reinterpret_cast<const uint8_t*>(hello.data()), hello.size())) return false;
    } else {
        if (!send_raw_frame(reinterpret_cast<const uint8_t*>(hello.data()), hello.size())) return false;
        if (recv_raw_frame(peer_raw, kMaxHelloBytes) != 1) return false;
    }

    auto fields = json::parse_flat_object(
        std::string_view(reinterpret_cast<const char*>(peer_raw.data()), peer_raw.size())
    );
    if (fields["proto"] != "lanhub-enc" || fields["id"].empty()) {
        return false;
    }

    crypto::Key32 peer_static_pub{};
    crypto::Key32 peer_eph_pub{};
    if (!crypto::from_hex_32(fields["static_pub"], peer_static_pub) ||
        !crypto::from_hex_32(fields["eph_pub"], peer_eph_pub)) {
        return false;
    }
    const std::string peer_nonce = fields["nonce"];
    if (peer_nonce.size() < 16) return false;

    const crypto::Key32 dh_ee = crypto::x25519(eph_priv, peer_eph_pub);
    const crypto::Key32 dh_ss = crypto::x25519(local_id.static_priv, peer_static_pub);

    uint8_t or_acc = 0;
    for (uint8_t b : dh_ee) or_acc |= b;
    if (or_acc == 0) return false;

    uint8_t ikm[64];
    std::memcpy(ikm, dh_ee.data(), 32);
    std::memcpy(ikm + 32, dh_ss.data(), 32);

    std::string salt_input = is_server ? (peer_nonce + "|" + local_nonce) : (local_nonce + "|" + peer_nonce);
    crypto::Digest32 salt = crypto::sha256(salt_input);
    crypto::Digest32 prk = crypto::hkdf_extract(salt.data(), salt.size(), ikm, sizeof(ikm));

    auto c2s = crypto::hkdf_expand(prk, "lanhub-v1-c2s", 32);
    auto s2c = crypto::hkdf_expand(prk, "lanhub-v1-s2c", 32);

    if (is_server) {
        std::memcpy(rx_key_.data(), c2s.data(), 32);
        std::memcpy(tx_key_.data(), s2c.data(), 32);
    } else {
        std::memcpy(tx_key_.data(), c2s.data(), 32);
        std::memcpy(rx_key_.data(), s2c.data(), 32);
    }

    out_peer.device_id = fields["id"];
    out_peer.device_name = fields["name"].empty() ? "Unknown Device" : fields["name"];
    out_peer.os_name = fields["os"].empty() ? "unknown" : fields["os"];
    out_peer.static_pub = peer_static_pub;
    out_peer.fingerprint_hex = crypto::to_hex(crypto::sha256(peer_static_pub.data(), 32));

    handshake_done_ = true;
    set_socket_timeout(sock_fd_, 400);
    return true;
}

bool EncryptedChannel::send_encrypted_payload(const uint8_t* plain, size_t len) {
    std::lock_guard<std::mutex> lock(send_mutex_);
    if (!handshake_done_ || sock_fd_ < 0) return false;

    const crypto::Nonce12 nonce = make_counter_nonce(tx_counter_++);
    auto ct = crypto::chacha20_poly1305_encrypt(
        tx_key_,
        nonce,
        reinterpret_cast<const uint8_t*>(kFrameAad),
        std::strlen(kFrameAad),
        plain,
        len
    );
    return send_raw_frame(ct.data(), ct.size());
}

bool EncryptedChannel::send_json(std::string_view json) {
    std::vector<uint8_t> plain(1 + json.size());
    plain[0] = static_cast<uint8_t>(FrameKind::Json);
    if (!json.empty()) {
        std::memcpy(plain.data() + 1, json.data(), json.size());
    }
    return send_encrypted_payload(plain.data(), plain.size());
}

bool EncryptedChannel::send_binary_chunk(std::string_view transfer_id, const uint8_t* data, size_t len) {
    if (transfer_id.size() > 255) return false;
    std::vector<uint8_t> plain(3 + transfer_id.size() + len);
    plain[0] = static_cast<uint8_t>(FrameKind::BinaryChunk);
    plain[1] = static_cast<uint8_t>((transfer_id.size() >> 8) & 0xffU);
    plain[2] = static_cast<uint8_t>(transfer_id.size() & 0xffU);
    std::memcpy(plain.data() + 3, transfer_id.data(), transfer_id.size());
    if (len > 0 && data != nullptr) {
        std::memcpy(plain.data() + 3 + transfer_id.size(), data, len);
    }
    return send_encrypted_payload(plain.data(), plain.size());
}

bool EncryptedChannel::send_video_frame(
    uint16_t width,
    uint16_t height,
    uint8_t codec,
    uint8_t is_keyframe,
    const uint8_t* data,
    size_t len
) {
    if (data == nullptr || len == 0 || len > kMaxFrameBytes - 64) return false;
    std::vector<uint8_t> plain(7 + len);
    plain[0] = static_cast<uint8_t>(FrameKind::VideoFrame);
    plain[1] = static_cast<uint8_t>((width >> 8) & 0xffU);
    plain[2] = static_cast<uint8_t>(width & 0xffU);
    plain[3] = static_cast<uint8_t>((height >> 8) & 0xffU);
    plain[4] = static_cast<uint8_t>(height & 0xffU);
    plain[5] = codec;
    plain[6] = is_keyframe;
    std::memcpy(plain.data() + 7, data, len);
    return send_encrypted_payload(plain.data(), plain.size());
}

int EncryptedChannel::recv_frame(DecryptedFrame& out_frame) {
    if (!handshake_done_ || sock_fd_ < 0) return -1;

    std::vector<uint8_t> raw;
    int rc = recv_raw_frame(raw, kMaxFrameBytes);
    if (rc <= 0) return rc;

    const crypto::Nonce12 nonce = make_counter_nonce(rx_counter_++);
    std::vector<uint8_t> plain;
    if (!crypto::chacha20_poly1305_decrypt(
            rx_key_,
            nonce,
            reinterpret_cast<const uint8_t*>(kFrameAad),
            std::strlen(kFrameAad),
            raw.data(),
            raw.size(),
            plain
        )) {
        return -1;
    }
    if (plain.empty()) return -1;

    uint8_t kind = plain[0];
    if (kind == static_cast<uint8_t>(FrameKind::Json)) {
        out_frame.kind = FrameKind::Json;
        out_frame.json.assign(reinterpret_cast<const char*>(plain.data() + 1), plain.size() - 1);
        out_frame.transfer_id.clear();
        out_frame.bytes.clear();
        return 1;
    }
    if (kind == static_cast<uint8_t>(FrameKind::BinaryChunk)) {
        if (plain.size() < 3) return -1;
        uint16_t id_len = static_cast<uint16_t>((plain[1] << 8) | plain[2]);
        if (plain.size() < static_cast<size_t>(3 + id_len)) return -1;
        out_frame.kind = FrameKind::BinaryChunk;
        out_frame.json.clear();
        out_frame.transfer_id.assign(reinterpret_cast<const char*>(plain.data() + 3), id_len);
        out_frame.bytes.assign(plain.begin() + 3 + id_len, plain.end());
        return 1;
    }
    if (kind == static_cast<uint8_t>(FrameKind::VideoFrame)) {
        if (plain.size() < 8) return -1;
        out_frame.kind = FrameKind::VideoFrame;
        out_frame.json.clear();
        out_frame.transfer_id.clear();
        out_frame.video_width = static_cast<uint16_t>((plain[1] << 8) | plain[2]);
        out_frame.video_height = static_cast<uint16_t>((plain[3] << 8) | plain[4]);
        out_frame.video_codec = plain[5];
        out_frame.video_keyframe = plain[6];
        out_frame.bytes.assign(plain.begin() + 7, plain.end());
        return 1;
    }
    return -1;
}

} // namespace lanhub
