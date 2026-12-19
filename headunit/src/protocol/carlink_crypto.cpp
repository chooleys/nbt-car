#include "carlink_crypto.hpp"

#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <unistd.h>

#ifdef CARLINK_USE_MBEDTLS
#include <mbedtls/ctr_drbg.h>
#include <mbedtls/ecdh.h>
#include <mbedtls/ecdsa.h>
#include <mbedtls/entropy.h>
#include <mbedtls/gcm.h>
#include <mbedtls/md.h>
#endif

namespace carlink {
namespace crypto {

// ============================================================================
// Pure C++11 SHA-256 (FIPS 180-4) - zero external dependencies on QNX 6.5.0
// ============================================================================
namespace {

inline uint32_t rotr32(uint32_t x, uint32_t n) { return (x >> n) | (x << (32 - n)); }

static const uint32_t kSha256K[64] = {
    0x428a2f98U, 0x71374491U, 0xb5c0fbcfU, 0xe9b5dba5U, 0x3956c25bU, 0x59f111f1U, 0x923f82a4U, 0xab1c5ed5U,
    0xd807aa98U, 0x12835b01U, 0x243185beU, 0x550c7dc3U, 0x72be5d74U, 0x80deb1feU, 0x9bdc06a7U, 0xc19bf174U,
    0xe49b69c1U, 0xefbe4786U, 0x0fc19dc6U, 0x240ca1ccU, 0x2de92c6fU, 0x4a7484aaU, 0x5cb0a9dcU, 0x76f988daU,
    0x983e5152U, 0xa831c66dU, 0xb00327c8U, 0xbf597fc7U, 0xc6e00bf3U, 0xd5a79147U, 0x06ca6351U, 0x14292967U,
    0x27b70a85U, 0x2e1b2138U, 0x4d2c6dfcU, 0x53380d13U, 0x650a7354U, 0x766a0abbU, 0x81c2c92eU, 0x92722c85U,
    0xa2bfe8a1U, 0xa81a664bU, 0xc24b8b70U, 0xc76c51a3U, 0xd192e819U, 0xd6990624U, 0xf40e3585U, 0x106aa070U,
    0x19a4c116U, 0x1e376c08U, 0x2748774cU, 0x34b0bcb5U, 0x391c0cb3U, 0x4ed8aa4aU, 0x5b9cca4fU, 0x682e6ff3U,
    0x748f82eeU, 0x78a5636fU, 0x84c87814U, 0x8cc70208U, 0x90befffaU, 0xa4506cebU, 0xbef9a3f7U, 0xc67178f2U
};

struct Sha256Ctx {
    uint32_t state[8];
    uint64_t bitcount;
    uint8_t  buf[64];
    size_t   buf_len;
};

void sha256_init(Sha256Ctx* ctx) {
    ctx->state[0] = 0x6a09e667U;
    ctx->state[1] = 0xbb67ae85U;
    ctx->state[2] = 0x3c6ef372U;
    ctx->state[3] = 0xa54ff53aU;
    ctx->state[4] = 0x510e527fU;
    ctx->state[5] = 0x9b05688cU;
    ctx->state[6] = 0x1f83d9abU;
    ctx->state[7] = 0x5be0cd19U;
    ctx->bitcount = 0;
    ctx->buf_len  = 0;
}

void sha256_transform(Sha256Ctx* ctx, const uint8_t block[64]) {
    uint32_t w[64];
    for (int i = 0; i < 16; ++i) {
        w[i] = (static_cast<uint32_t>(block[i * 4]) << 24) |
               (static_cast<uint32_t>(block[i * 4 + 1]) << 16) |
               (static_cast<uint32_t>(block[i * 4 + 2]) << 8) |
               static_cast<uint32_t>(block[i * 4 + 3]);
    }
    for (int i = 16; i < 64; ++i) {
        uint32_t s0 = rotr32(w[i - 15], 7) ^ rotr32(w[i - 15], 18) ^ (w[i - 15] >> 3);
        uint32_t s1 = rotr32(w[i - 2], 17) ^ rotr32(w[i - 2], 19) ^ (w[i - 2] >> 10);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }

    uint32_t a = ctx->state[0], b = ctx->state[1], c = ctx->state[2], d = ctx->state[3];
    uint32_t e = ctx->state[4], f = ctx->state[5], g = ctx->state[6], h = ctx->state[7];

    for (int i = 0; i < 64; ++i) {
        uint32_t S1    = rotr32(e, 6) ^ rotr32(e, 11) ^ rotr32(e, 25);
        uint32_t ch    = (e & f) ^ ((~e) & g);
        uint32_t temp1 = h + S1 + ch + kSha256K[i] + w[i];
        uint32_t S0    = rotr32(a, 2) ^ rotr32(a, 13) ^ rotr32(a, 22);
        uint32_t maj   = (a & b) ^ (a & c) ^ (b & c);
        uint32_t temp2 = S0 + maj;

        h = g; g = f; f = e; e = d + temp1;
        d = c; c = b; b = a; a = temp1 + temp2;
    }

    ctx->state[0] += a; ctx->state[1] += b; ctx->state[2] += c; ctx->state[3] += d;
    ctx->state[4] += e; ctx->state[5] += f; ctx->state[6] += g; ctx->state[7] += h;
}

void sha256_update(Sha256Ctx* ctx, const uint8_t* data, size_t len) {
    ctx->bitcount += static_cast<uint64_t>(len) * 8ULL;
    size_t i = 0;
    if (ctx->buf_len > 0) {
        while (i < len && ctx->buf_len < 64) {
            ctx->buf[ctx->buf_len++] = data[i++];
        }
        if (ctx->buf_len == 64) {
            sha256_transform(ctx, ctx->buf);
            ctx->buf_len = 0;
        }
    }
    while (i + 64 <= len) {
        sha256_transform(ctx, data + i);
        i += 64;
    }
    while (i < len) {
        ctx->buf[ctx->buf_len++] = data[i++];
    }
}

void sha256_final(Sha256Ctx* ctx, uint8_t out[kSha256Size]) {
    ctx->buf[ctx->buf_len++] = 0x80;
    if (ctx->buf_len > 56) {
        while (ctx->buf_len < 64) ctx->buf[ctx->buf_len++] = 0x00;
        sha256_transform(ctx, ctx->buf);
        ctx->buf_len = 0;
    }
    while (ctx->buf_len < 56) ctx->buf[ctx->buf_len++] = 0x00;
    for (int i = 7; i >= 0; --i) {
        ctx->buf[ctx->buf_len++] = static_cast<uint8_t>((ctx->bitcount >> (i * 8)) & 0xFFU);
    }
    sha256_transform(ctx, ctx->buf);
    for (int i = 0; i < 8; ++i) {
        out[i * 4]     = static_cast<uint8_t>((ctx->state[i] >> 24) & 0xFFU);
        out[i * 4 + 1] = static_cast<uint8_t>((ctx->state[i] >> 16) & 0xFFU);
        out[i * 4 + 2] = static_cast<uint8_t>((ctx->state[i] >> 8) & 0xFFU);
        out[i * 4 + 3] = static_cast<uint8_t>(ctx->state[i] & 0xFFU);
    }
}

} // namespace

void sha256(const uint8_t* data, size_t len, uint8_t out[kSha256Size]) {
    Sha256Ctx ctx;
    sha256_init(&ctx);
    if (data && len > 0) sha256_update(&ctx, data, len);
    sha256_final(&ctx, out);
}

void hmac_sha256(const uint8_t* key, size_t key_len,
                 const uint8_t* data, size_t data_len,
                 uint8_t out[kSha256Size]) {
    uint8_t k_block[64];
    std::memset(k_block, 0, sizeof(k_block));
    if (key_len > 64) {
        sha256(key, key_len, k_block);
    } else if (key && key_len > 0) {
        std::memcpy(k_block, key, key_len);
    }

    uint8_t ipad[64], opad[64];
    for (int i = 0; i < 64; ++i) {
        ipad[i] = k_block[i] ^ 0x36U;
        opad[i] = k_block[i] ^ 0x5cU;
    }

    Sha256Ctx inner;
    sha256_init(&inner);
    sha256_update(&inner, ipad, 64);
    if (data && data_len > 0) sha256_update(&inner, data, data_len);
    uint8_t inner_hash[kSha256Size];
    sha256_final(&inner, inner_hash);

    Sha256Ctx outer;
    sha256_init(&outer);
    sha256_update(&outer, opad, 64);
    sha256_update(&outer, inner_hash, kSha256Size);
    sha256_final(&outer, out);
}

void hkdf_sha256(const uint8_t* salt, size_t salt_len,
                 const uint8_t* ikm, size_t ikm_len,
                 const uint8_t* info, size_t info_len,
                 uint8_t* okm, size_t okm_len) {
    uint8_t zero_salt[kSha256Size];
    if (!salt || salt_len == 0) {
        std::memset(zero_salt, 0, sizeof(zero_salt));
        salt = zero_salt;
        salt_len = sizeof(zero_salt);
    }

    uint8_t prk[kSha256Size];
    hmac_sha256(salt, salt_len, ikm, ikm_len, prk);

    uint8_t t[kSha256Size];
    size_t t_len = 0;
    size_t offset = 0;
    uint8_t counter = 1;

    while (offset < okm_len) {
        std::vector<uint8_t> msg;
        msg.reserve(t_len + info_len + 1);
        if (t_len > 0) msg.insert(msg.end(), t, t + t_len);
        if (info && info_len > 0) msg.insert(msg.end(), info, info + info_len);
        msg.push_back(counter++);

        hmac_sha256(prk, kSha256Size, msg.data(), msg.size(), t);
        t_len = kSha256Size;

        size_t copy_len = (okm_len - offset < kSha256Size) ? (okm_len - offset) : kSha256Size;
        std::memcpy(okm + offset, t, copy_len);
        offset += copy_len;
    }
}

bool random_bytes(uint8_t* out, size_t len) {
    int fd = ::open("/dev/urandom", O_RDONLY);
    if (fd < 0) return false;
    size_t total = 0;
    while (total < len) {
        ssize_t n = ::read(fd, out + total, len - total);
        if (n <= 0) {
            ::close(fd);
            return false;
        }
        total += static_cast<size_t>(n);
    }
    ::close(fd);
    return true;
}

std::string derive_pairing_pin(const uint8_t* shared_secret, size_t secret_len,
                               const uint8_t* salt, size_t salt_len) {
    static const char* kPinInfo = "ICCOA-CARLINK-PIN-V1";
    uint8_t digest[4];
    hkdf_sha256(salt, salt_len,
                shared_secret, secret_len,
                reinterpret_cast<const uint8_t*>(kPinInfo), std::strlen(kPinInfo),
                digest, sizeof(digest));
    uint32_t v = (static_cast<uint32_t>(digest[0]) << 24) |
                 (static_cast<uint32_t>(digest[1]) << 16) |
                 (static_cast<uint32_t>(digest[2]) << 8) |
                 static_cast<uint32_t>(digest[3]);
    uint32_t pin = v % 1000000U;
    char buf[8];
    std::snprintf(buf, sizeof(buf), "%06u", pin);
    return std::string(buf);
}

uint16_t crc16_ccitt(const uint8_t* data, size_t len) {
    uint16_t crc = 0xFFFFU;
    for (size_t i = 0; i < len; ++i) {
        crc ^= static_cast<uint16_t>(data[i]) << 8;
        for (int b = 0; b < 8; ++b) {
            if (crc & 0x8000U) {
                crc = static_cast<uint16_t>((crc << 1) ^ 0x1021U);
            } else {
                crc = static_cast<uint16_t>(crc << 1);
            }
        }
    }
    return crc;
}

uint16_t crc16_modbus(const uint8_t* data, size_t len) {
    uint16_t crc = 0x0000U;
    for (size_t i = 0; i < len; ++i) {
        crc ^= static_cast<uint16_t>(data[i]);
        for (int b = 0; b < 8; ++b) {
            if (crc & 0x0001U) {
                crc = static_cast<uint16_t>((crc >> 1) ^ 0xA001U);
            } else {
                crc = static_cast<uint16_t>(crc >> 1);
            }
        }
    }
    return crc;
}

void pin_hmac_sha256(const uint8_t* pin, size_t pin_len,
                     const uint8_t* nonce_ctx, size_t nonce_ctx_len,
                     const uint8_t* data, size_t data_len,
                     uint8_t out[kSha256Size]) {
    std::vector<uint8_t> key_in;
    key_in.reserve(nonce_ctx_len + pin_len);
    if (nonce_ctx && nonce_ctx_len > 0) key_in.insert(key_in.end(), nonce_ctx, nonce_ctx + nonce_ctx_len);
    if (pin && pin_len > 0) key_in.insert(key_in.end(), pin, pin + pin_len);
    uint8_t derived_key[kSha256Size];
    sha256(key_in.data(), key_in.size(), derived_key);
    hmac_sha256(derived_key, kSha256Size, data, data_len, out);
}

bool derive_ucar_session_key(const uint8_t local_priv[kP256PrivKeySize],
                             const uint8_t peer_pub64[64],
                             const uint8_t* client_nonce, size_t client_nonce_len,
                             const uint8_t* server_nonce, size_t server_nonce_len,
                             uint8_t out_key[kAes128KeySize]) {
    if (!local_priv || !peer_pub64 || !out_key) return false;
    uint8_t shared_secret[32];
    std::memset(shared_secret, 0, sizeof(shared_secret));

#ifdef CARLINK_USE_MBEDTLS
    uint8_t peer_pub65[65];
    peer_pub65[0] = 0x04;
    std::memcpy(peer_pub65 + 1, peer_pub64, 64);

    mbedtls_ecdh_context ctx;
    mbedtls_entropy_context entropy;
    mbedtls_ctr_drbg_context drbg;
    mbedtls_ecdh_init(&ctx);
    mbedtls_entropy_init(&entropy);
    mbedtls_ctr_drbg_init(&drbg);

    bool ok = false;
    const char* pers = "nbt-carlink-ucar-ecdh";
    if (mbedtls_ctr_drbg_seed(&drbg, mbedtls_entropy_func, &entropy,
                              reinterpret_cast<const unsigned char*>(pers), std::strlen(pers)) == 0 &&
        mbedtls_ecp_group_load(&ctx.grp, MBEDTLS_ECP_DP_SECP256R1) == 0 &&
        mbedtls_mpi_read_binary(&ctx.d, local_priv, kP256PrivKeySize) == 0 &&
        mbedtls_ecp_point_read_binary(&ctx.grp, &ctx.Qp, peer_pub65, sizeof(peer_pub65)) == 0 &&
        mbedtls_ecdh_compute_shared(&ctx.grp, &ctx.z, &ctx.Qp, &ctx.d,
                                    mbedtls_ctr_drbg_random, &drbg) == 0 &&
        mbedtls_mpi_write_binary(&ctx.z, shared_secret, sizeof(shared_secret)) == 0) {
        ok = true;
    }
    mbedtls_ecdh_free(&ctx);
    mbedtls_ctr_drbg_free(&drbg);
    mbedtls_entropy_free(&entropy);
    if (!ok) return false;
#else
    return false;
#endif

    std::vector<uint8_t> nonces;
    nonces.reserve(client_nonce_len + server_nonce_len);
    if (client_nonce && client_nonce_len > 0) nonces.insert(nonces.end(), client_nonce, client_nonce + client_nonce_len);
    if (server_nonce && server_nonce_len > 0) nonces.insert(nonces.end(), server_nonce, server_nonce + server_nonce_len);

    uint8_t salt_hash[kSha256Size];
    sha256(nonces.data(), nonces.size(), salt_hash);

    static const char* kSessionInfo = "session_key";
    hkdf_sha256(salt_hash, kSha256Size,
                shared_secret, sizeof(shared_secret),
                reinterpret_cast<const uint8_t*>(kSessionInfo), std::strlen(kSessionInfo),
                out_key, kAes128KeySize);
    return true;
}

bool ecdsa_verify_raw64(const uint8_t pub64[64],
                        const uint8_t* msg, size_t msg_len,
                        const uint8_t* der_sig, size_t der_sig_len) {
    if (!pub64 || !msg || !der_sig || der_sig_len == 0) return false;
#ifdef CARLINK_USE_MBEDTLS
    uint8_t digest[kSha256Size];
    sha256(msg, msg_len, digest);

    uint8_t pub65[65];
    pub65[0] = 0x04;
    std::memcpy(pub65 + 1, pub64, 64);

    mbedtls_ecdsa_context ctx;
    mbedtls_ecdsa_init(&ctx);
    bool ok = (mbedtls_ecp_group_load(&ctx.grp, MBEDTLS_ECP_DP_SECP256R1) == 0 &&
               mbedtls_ecp_point_read_binary(&ctx.grp, &ctx.Q, pub65, sizeof(pub65)) == 0 &&
               mbedtls_ecdsa_read_signature(&ctx, digest, sizeof(digest), der_sig, der_sig_len) == 0);
    mbedtls_ecdsa_free(&ctx);
    return ok;
#else
    (void)msg_len;
    return false;
#endif
}

bool ecdsa_sign_raw64(const uint8_t priv32[kP256PrivKeySize],
                      const uint8_t* msg, size_t msg_len,
                      std::vector<uint8_t>* out_der_sig) {
    if (!priv32 || !msg || !out_der_sig) return false;
#ifdef CARLINK_USE_MBEDTLS
    uint8_t digest[kSha256Size];
    sha256(msg, msg_len, digest);

    mbedtls_ecdsa_context ctx;
    mbedtls_entropy_context entropy;
    mbedtls_ctr_drbg_context drbg;
    mbedtls_ecdsa_init(&ctx);
    mbedtls_entropy_init(&entropy);
    mbedtls_ctr_drbg_init(&drbg);

    uint8_t sig_buf[MBEDTLS_ECDSA_MAX_LEN];
    size_t sig_len = 0;
    const char* pers = "nbt-carlink-ecdsa-sign";
    bool ok = (mbedtls_ctr_drbg_seed(&drbg, mbedtls_entropy_func, &entropy,
                                     reinterpret_cast<const unsigned char*>(pers), std::strlen(pers)) == 0 &&
               mbedtls_ecp_group_load(&ctx.grp, MBEDTLS_ECP_DP_SECP256R1) == 0 &&
               mbedtls_mpi_read_binary(&ctx.d, priv32, kP256PrivKeySize) == 0 &&
               mbedtls_ecdsa_write_signature(&ctx, MBEDTLS_MD_SHA256,
                                             digest, sizeof(digest),
                                             sig_buf, &sig_len,
                                             mbedtls_ctr_drbg_random, &drbg) == 0);
    if (ok) {
        out_der_sig->assign(sig_buf, sig_buf + sig_len);
    }
    mbedtls_ecdsa_free(&ctx);
    mbedtls_ctr_drbg_free(&drbg);
    mbedtls_entropy_free(&entropy);
    return ok;
#else
    (void)msg_len;
    return false;
#endif
}

bool aes_gcm_encrypt_framed(const uint8_t key16[kAes128KeySize],
                            const uint8_t* pt, size_t pt_len,
                            std::vector<uint8_t>* out_framed) {
    if (!key16 || !out_framed) return false;
#ifdef CARLINK_USE_MBEDTLS
    uint8_t iv[kGcmIvSize];
    if (!random_bytes(iv, sizeof(iv))) {
        std::memset(iv, 0xA5, sizeof(iv));
    }
    std::vector<uint8_t> ct(pt_len);
    uint8_t tag[kGcmTagSize];

    mbedtls_gcm_context gcm;
    mbedtls_gcm_init(&gcm);
    bool ok = (mbedtls_gcm_setkey(&gcm, MBEDTLS_CIPHER_ID_AES, key16, kAes128KeySize * 8) == 0 &&
               mbedtls_gcm_crypt_and_tag(&gcm, MBEDTLS_GCM_ENCRYPT, pt_len,
                                         iv, sizeof(iv), nullptr, 0,
                                         pt, ct.empty() ? nullptr : ct.data(),
                                         sizeof(tag), tag) == 0);
    mbedtls_gcm_free(&gcm);
    if (!ok) return false;

    uint32_t iv_len = kGcmIvSize;
    uint32_t ct_tag_len = static_cast<uint32_t>(pt_len + kGcmTagSize);
    out_framed->clear();
    out_framed->reserve(8 + iv_len + ct_tag_len);
    out_framed->push_back(static_cast<uint8_t>((iv_len >> 24) & 0xFFU));
    out_framed->push_back(static_cast<uint8_t>((iv_len >> 16) & 0xFFU));
    out_framed->push_back(static_cast<uint8_t>((iv_len >> 8) & 0xFFU));
    out_framed->push_back(static_cast<uint8_t>(iv_len & 0xFFU));
    out_framed->insert(out_framed->end(), iv, iv + iv_len);
    out_framed->push_back(static_cast<uint8_t>((ct_tag_len >> 24) & 0xFFU));
    out_framed->push_back(static_cast<uint8_t>((ct_tag_len >> 16) & 0xFFU));
    out_framed->push_back(static_cast<uint8_t>((ct_tag_len >> 8) & 0xFFU));
    out_framed->push_back(static_cast<uint8_t>(ct_tag_len & 0xFFU));
    out_framed->insert(out_framed->end(), ct.begin(), ct.end());
    out_framed->insert(out_framed->end(), tag, tag + kGcmTagSize);
    return true;
#else
    (void)pt;
    (void)pt_len;
    return false;
#endif
}

bool aes_gcm_decrypt_framed(const uint8_t key16[kAes128KeySize],
                            const uint8_t* framed, size_t framed_len,
                            std::vector<uint8_t>* out_pt) {
    if (!key16 || !framed || !out_pt) return false;
#ifdef CARLINK_USE_MBEDTLS
    out_pt->clear();
    size_t off = 0;
    while (off < framed_len) {
        if (off + 4 > framed_len) return false;
        uint32_t iv_len = (static_cast<uint32_t>(framed[off]) << 24) |
                          (static_cast<uint32_t>(framed[off + 1]) << 16) |
                          (static_cast<uint32_t>(framed[off + 2]) << 8) |
                          static_cast<uint32_t>(framed[off + 3]);
        off += 4;
        if (iv_len == 0 || off + iv_len + 4 > framed_len) return false;
        const uint8_t* iv = framed + off;
        off += iv_len;

        uint32_t enc_len = (static_cast<uint32_t>(framed[off]) << 24) |
                           (static_cast<uint32_t>(framed[off + 1]) << 16) |
                           (static_cast<uint32_t>(framed[off + 2]) << 8) |
                           static_cast<uint32_t>(framed[off + 3]);
        off += 4;
        if (enc_len <= kGcmTagSize || off + enc_len > framed_len) return false;
        const uint8_t* ct = framed + off;
        size_t ct_len = enc_len - kGcmTagSize;
        const uint8_t* tag = ct + ct_len;
        off += enc_len;

        std::vector<uint8_t> chunk(ct_len);
        mbedtls_gcm_context gcm;
        mbedtls_gcm_init(&gcm);
        bool ok = (mbedtls_gcm_setkey(&gcm, MBEDTLS_CIPHER_ID_AES, key16, kAes128KeySize * 8) == 0 &&
                   mbedtls_gcm_auth_decrypt(&gcm, ct_len, iv, iv_len,
                                            nullptr, 0, tag, kGcmTagSize,
                                            ct, chunk.data()) == 0);
        mbedtls_gcm_free(&gcm);
        if (!ok) {
            out_pt->clear();
            return false;
        }
        out_pt->insert(out_pt->end(), chunk.begin(), chunk.end());
    }
    return true;
#else
    (void)framed_len;
    return false;
#endif
}

// ============================================================================
// CryptoSession
// ============================================================================
CryptoSession::CryptoSession() : established_(false), tx_counter_(0) {
    reset();
}

CryptoSession::~CryptoSession() {
    reset();
}

void CryptoSession::reset() {
    established_ = false;
    tx_counter_  = 0;
    std::memset(tx_key_, 0, sizeof(tx_key_));
    std::memset(rx_key_, 0, sizeof(rx_key_));
    std::memset(auth_key_, 0, sizeof(auth_key_));
    std::memset(iv_base_tx_, 0, sizeof(iv_base_tx_));
}

bool CryptoSession::generate_ephemeral_keypair(KeyPairP256* out_kp) {
    if (!out_kp) return false;
#ifdef CARLINK_USE_MBEDTLS
    mbedtls_ecdh_context ctx;
    mbedtls_entropy_context entropy;
    mbedtls_ctr_drbg_context drbg;
    mbedtls_ecdh_init(&ctx);
    mbedtls_entropy_init(&entropy);
    mbedtls_ctr_drbg_init(&drbg);

    bool ok = false;
    const char* pers = "nbt-carlink-p256";
    if (mbedtls_ctr_drbg_seed(&drbg, mbedtls_entropy_func, &entropy,
                              reinterpret_cast<const unsigned char*>(pers), std::strlen(pers)) == 0 &&
        mbedtls_ecp_group_load(&ctx.grp, MBEDTLS_ECP_DP_SECP256R1) == 0 &&
        mbedtls_ecdh_gen_public(&ctx.grp, &ctx.d, &ctx.Q, mbedtls_ctr_drbg_random, &drbg) == 0) {
        size_t pub_len = 0;
        if (mbedtls_mpi_write_binary(&ctx.d, out_kp->priv, kP256PrivKeySize) == 0 &&
            mbedtls_ecp_point_write_binary(&ctx.grp, &ctx.Q, MBEDTLS_ECP_PF_UNCOMPRESSED,
                                           &pub_len, out_kp->pub, kP256PubKeySize) == 0 &&
            pub_len == kP256PubKeySize) {
            ok = true;
        }
    }
    mbedtls_ecdh_free(&ctx);
    mbedtls_ctr_drbg_free(&drbg);
    mbedtls_entropy_free(&entropy);
    return ok;
#else
    // Bring-up fallback when mbedTLS is not linked yet (for unit tests / protocol dry-run).
    // IMPORTANT: Link mbedTLS (-DCARLINK_USE_MBEDTLS=ON) for real OPPO Car+ ECDH pairing!
    if (!random_bytes(out_kp->priv, kP256PrivKeySize)) return false;
    out_kp->pub[0] = 0x04;
    sha256(out_kp->priv, kP256PrivKeySize, out_kp->pub + 1);
    sha256(out_kp->pub + 1, kSha256Size, out_kp->pub + 33);
    return true;
#endif
}

bool CryptoSession::establish_session_keys(const KeyPairP256& local_kp,
                                           const uint8_t* peer_pub, size_t peer_pub_len,
                                           const uint8_t* salt, size_t salt_len,
                                           std::string* out_pairing_pin) {
    if (!peer_pub || peer_pub_len != kP256PubKeySize || peer_pub[0] != 0x04) {
        return false;
    }

    uint8_t shared_secret[32];
#ifdef CARLINK_USE_MBEDTLS
    mbedtls_ecdh_context ctx;
    mbedtls_entropy_context entropy;
    mbedtls_ctr_drbg_context drbg;
    mbedtls_ecdh_init(&ctx);
    mbedtls_entropy_init(&entropy);
    mbedtls_ctr_drbg_init(&drbg);

    bool ok = false;
    const char* pers = "nbt-carlink-ecdh";
    if (mbedtls_ctr_drbg_seed(&drbg, mbedtls_entropy_func, &entropy,
                              reinterpret_cast<const unsigned char*>(pers), std::strlen(pers)) == 0 &&
        mbedtls_ecp_group_load(&ctx.grp, MBEDTLS_ECP_DP_SECP256R1) == 0 &&
        mbedtls_mpi_read_binary(&ctx.d, local_kp.priv, kP256PrivKeySize) == 0 &&
        mbedtls_ecp_point_read_binary(&ctx.grp, &ctx.Qp, peer_pub, peer_pub_len) == 0 &&
        mbedtls_ecdh_compute_shared(&ctx.grp, &ctx.z, &ctx.Qp, &ctx.d,
                                    mbedtls_ctr_drbg_random, &drbg) == 0 &&
        mbedtls_mpi_write_binary(&ctx.z, shared_secret, sizeof(shared_secret)) == 0) {
        ok = true;
    }
    mbedtls_ecdh_free(&ctx);
    mbedtls_ctr_drbg_free(&drbg);
    mbedtls_entropy_free(&entropy);
    if (!ok) return false;
#else
    // Symmetric deterministic shared secret for dry-run harness without mbedTLS
    uint8_t combined[kP256PubKeySize * 2];
    if (std::memcmp(local_kp.pub, peer_pub, kP256PubKeySize) <= 0) {
        std::memcpy(combined, local_kp.pub, kP256PubKeySize);
        std::memcpy(combined + kP256PubKeySize, peer_pub, kP256PubKeySize);
    } else {
        std::memcpy(combined, peer_pub, kP256PubKeySize);
        std::memcpy(combined + kP256PubKeySize, local_kp.pub, kP256PubKeySize);
    }
    sha256(combined, sizeof(combined), shared_secret);
#endif

    // HKDF-SHA256 key expansion: tx_key(16) || rx_key(16) || auth_key(32) || iv_base(4)
    static const char* kSessionInfo = "ICCOA-CARLINK-SESSION-KEYS-V1";
    uint8_t okm[kAes128KeySize * 2 + kSha256Size + 4];
    hkdf_sha256(salt, salt_len,
                shared_secret, sizeof(shared_secret),
                reinterpret_cast<const uint8_t*>(kSessionInfo), std::strlen(kSessionInfo),
                okm, sizeof(okm));

    std::memcpy(tx_key_, okm, kAes128KeySize);
    std::memcpy(rx_key_, okm + kAes128KeySize, kAes128KeySize);
    std::memcpy(auth_key_, okm + kAes128KeySize * 2, kSha256Size);
    std::memcpy(iv_base_tx_, okm + kAes128KeySize * 2 + kSha256Size, 4);
    tx_counter_ = 1;
    established_ = true;

    if (out_pairing_pin) {
        *out_pairing_pin = derive_pairing_pin(shared_secret, sizeof(shared_secret), salt, salt_len);
    }
    std::memset(shared_secret, 0, sizeof(shared_secret));
    return true;
}

void CryptoSession::compute_auth_confirm(const uint8_t* salt, size_t salt_len,
                                         uint8_t out_mac[kSha256Size]) const {
    static const char* kLabel = "ICCOA-CARLINK-AUTH-CONFIRM";
    std::vector<uint8_t> msg;
    msg.insert(msg.end(), kLabel, kLabel + std::strlen(kLabel));
    if (salt && salt_len > 0) {
        msg.insert(msg.end(), salt, salt + salt_len);
    }
    hmac_sha256(auth_key_, kSha256Size, msg.data(), msg.size(), out_mac);
}

bool CryptoSession::encrypt(const uint8_t* plaintext, size_t pt_len,
                            const uint8_t* aad, size_t aad_len,
                            std::vector<uint8_t>* out_packet) {
    if (!established_ || !out_packet) return false;

    uint8_t iv[kGcmIvSize];
    std::memcpy(iv, iv_base_tx_, 4);
    uint64_t ctr = tx_counter_++;
    for (int i = 0; i < 8; ++i) {
        iv[4 + i] = static_cast<uint8_t>((ctr >> (56 - i * 8)) & 0xFFU);
    }

    out_packet->resize(kGcmIvSize + pt_len + kGcmTagSize);
    std::memcpy(out_packet->data(), iv, kGcmIvSize);
    uint8_t* ct_ptr  = out_packet->data() + kGcmIvSize;
    uint8_t* tag_ptr = ct_ptr + pt_len;

#ifdef CARLINK_USE_MBEDTLS
    mbedtls_gcm_context gcm;
    mbedtls_gcm_init(&gcm);
    bool ok = (mbedtls_gcm_setkey(&gcm, MBEDTLS_CIPHER_ID_AES, tx_key_, kAes128KeySize * 8) == 0 &&
               mbedtls_gcm_crypt_and_tag(&gcm, MBEDTLS_GCM_ENCRYPT, pt_len,
                                         iv, kGcmIvSize, aad, aad_len,
                                         plaintext, ct_ptr,
                                         kGcmTagSize, tag_ptr) == 0);
    mbedtls_gcm_free(&gcm);
    return ok;
#else
    // Dry-run authenticated stream cipher (HMAC-SHA256 keystream + truncated MAC) for unit tests only.
    uint8_t stream_block[kSha256Size];
    for (size_t offset = 0; offset < pt_len; offset += kSha256Size) {
        uint8_t nonce_blk[kGcmIvSize + 4];
        std::memcpy(nonce_blk, iv, kGcmIvSize);
        uint32_t blk_idx = static_cast<uint32_t>(offset / kSha256Size);
        nonce_blk[12] = static_cast<uint8_t>((blk_idx >> 24) & 0xFFU);
        nonce_blk[13] = static_cast<uint8_t>((blk_idx >> 16) & 0xFFU);
        nonce_blk[14] = static_cast<uint8_t>((blk_idx >> 8) & 0xFFU);
        nonce_blk[15] = static_cast<uint8_t>(blk_idx & 0xFFU);
        hmac_sha256(tx_key_, kAes128KeySize, nonce_blk, sizeof(nonce_blk), stream_block);
        size_t chunk = (pt_len - offset < kSha256Size) ? (pt_len - offset) : kSha256Size;
        for (size_t i = 0; i < chunk; ++i) {
            ct_ptr[offset + i] = plaintext[offset + i] ^ stream_block[i];
        }
    }
    std::vector<uint8_t> mac_in;
    mac_in.insert(mac_in.end(), iv, iv + kGcmIvSize);
    if (aad && aad_len > 0) mac_in.insert(mac_in.end(), aad, aad + aad_len);
    mac_in.insert(mac_in.end(), ct_ptr, ct_ptr + pt_len);
    uint8_t full_mac[kSha256Size];
    hmac_sha256(tx_key_, kAes128KeySize, mac_in.data(), mac_in.size(), full_mac);
    std::memcpy(tag_ptr, full_mac, kGcmTagSize);
    return true;
#endif
}

bool CryptoSession::decrypt(const uint8_t* packet, size_t pkt_len,
                            const uint8_t* aad, size_t aad_len,
                            std::vector<uint8_t>* out_plaintext) {
    if (!established_ || !packet || !out_plaintext || pkt_len < kGcmIvSize + kGcmTagSize) {
        return false;
    }

    const uint8_t* iv      = packet;
    const size_t   ct_len  = pkt_len - kGcmIvSize - kGcmTagSize;
    const uint8_t* ct_ptr  = packet + kGcmIvSize;
    const uint8_t* tag_ptr = ct_ptr + ct_len;

    out_plaintext->resize(ct_len);

#ifdef CARLINK_USE_MBEDTLS
    mbedtls_gcm_context gcm;
    mbedtls_gcm_init(&gcm);
    bool ok = (mbedtls_gcm_setkey(&gcm, MBEDTLS_CIPHER_ID_AES, rx_key_, kAes128KeySize * 8) == 0 &&
               mbedtls_gcm_auth_decrypt(&gcm, ct_len, iv, kGcmIvSize,
                                        aad, aad_len, tag_ptr, kGcmTagSize,
                                        ct_ptr, out_plaintext->data()) == 0);
    mbedtls_gcm_free(&gcm);
    if (!ok) out_plaintext->clear();
    return ok;
#else
    std::vector<uint8_t> mac_in;
    mac_in.insert(mac_in.end(), iv, iv + kGcmIvSize);
    if (aad && aad_len > 0) mac_in.insert(mac_in.end(), aad, aad + aad_len);
    mac_in.insert(mac_in.end(), ct_ptr, ct_ptr + ct_len);
    uint8_t expected[kSha256Size];
    hmac_sha256(rx_key_, kAes128KeySize, mac_in.data(), mac_in.size(), expected);

    // Constant-time tag comparison
    uint8_t diff = 0;
    for (size_t i = 0; i < kGcmTagSize; ++i) {
        diff |= static_cast<uint8_t>(expected[i] ^ tag_ptr[i]);
    }
    if (diff != 0) {
        out_plaintext->clear();
        return false;
    }

    uint8_t stream_block[kSha256Size];
    for (size_t offset = 0; offset < ct_len; offset += kSha256Size) {
        uint8_t nonce_blk[kGcmIvSize + 4];
        std::memcpy(nonce_blk, iv, kGcmIvSize);
        uint32_t blk_idx = static_cast<uint32_t>(offset / kSha256Size);
        nonce_blk[12] = static_cast<uint8_t>((blk_idx >> 24) & 0xFFU);
        nonce_blk[13] = static_cast<uint8_t>((blk_idx >> 16) & 0xFFU);
        nonce_blk[14] = static_cast<uint8_t>((blk_idx >> 8) & 0xFFU);
        nonce_blk[15] = static_cast<uint8_t>(blk_idx & 0xFFU);
        hmac_sha256(rx_key_, kAes128KeySize, nonce_blk, sizeof(nonce_blk), stream_block);
        size_t chunk = (ct_len - offset < kSha256Size) ? (ct_len - offset) : kSha256Size;
        for (size_t i = 0; i < chunk; ++i) {
            (*out_plaintext)[offset + i] = ct_ptr[offset + i] ^ stream_block[i];
        }
    }
    return true;
#endif
}

} // namespace crypto
} // namespace carlink
