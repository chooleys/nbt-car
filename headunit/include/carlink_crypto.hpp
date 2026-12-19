#pragma once

#include <cstddef>
#include <stdint.h>
#include <vector>
#include <string>

namespace carlink {
namespace crypto {

static const size_t kSha256Size      = 32;
static const size_t kAes128KeySize   = 16;
static const size_t kGcmIvSize       = 12;
static const size_t kGcmTagSize      = 16;
static const size_t kP256PrivKeySize = 32;
static const size_t kP256PubKeySize  = 65; // Uncompressed 0x04 || X(32) || Y(32)

// Pure C++11 RFC 6234 / RFC 2104 / RFC 5869 primitives (zero external deps on QNX 6.5.0)
void sha256(const uint8_t* data, size_t len, uint8_t out[kSha256Size]);

void hmac_sha256(const uint8_t* key, size_t key_len,
                 const uint8_t* data, size_t data_len,
                 uint8_t out[kSha256Size]);

void hkdf_sha256(const uint8_t* salt, size_t salt_len,
                 const uint8_t* ikm, size_t ikm_len,
                 const uint8_t* info, size_t info_len,
                 uint8_t* okm, size_t okm_len);

// Secure random bytes via /dev/urandom (QNX random service / POSIX)
bool random_bytes(uint8_t* out, size_t len);

// Derive 6-digit visual pairing PIN from shared secret & transcript salt
std::string derive_pairing_pin(const uint8_t* shared_secret, size_t secret_len,
                               const uint8_t* salt, size_t salt_len);

// CRC-16/CCITT-FALSE (poly 0x1021, init 0xFFFF)
uint16_t crc16_ccitt(const uint8_t* data, size_t len);

// Real OPPO Car+ / ICCOA UCar 20-byte header checksum: CRC-16/MODBUS (init 0x0000, poly 0xA001)
uint16_t crc16_modbus(const uint8_t* data, size_t len);

// Real OPPO Car+ PIN HMAC: HMAC-SHA256(key = SHA256(nonce_ctx || pin), msg = data)
void pin_hmac_sha256(const uint8_t* pin, size_t pin_len,
                     const uint8_t* nonce_ctx, size_t nonce_ctx_len,
                     const uint8_t* data, size_t data_len,
                     uint8_t out[kSha256Size]);

// Real OPPO Car+ ECDH P-256 + HKDF-SHA256("session_key", 16B) using 64-byte raw X||Y peer pubkey
bool derive_ucar_session_key(const uint8_t local_priv[kP256PrivKeySize],
                             const uint8_t peer_pub64[64],
                             const uint8_t* client_nonce, size_t client_nonce_len,
                             const uint8_t* server_nonce, size_t server_nonce_len,
                             uint8_t out_key[kAes128KeySize]);

// Real OPPO Car+ P-256 ECDSA-SHA256 verify / sign (DER signature, 64-byte raw X||Y pubkey)
bool ecdsa_verify_raw64(const uint8_t pub64[64],
                        const uint8_t* msg, size_t msg_len,
                        const uint8_t* der_sig, size_t der_sig_len);

bool ecdsa_sign_raw64(const uint8_t priv32[kP256PrivKeySize],
                      const uint8_t* msg, size_t msg_len,
                      std::vector<uint8_t>* out_der_sig);

// Real OPPO Car+ AES-128-GCM framed payload: [uint32 BE iv_len][iv][uint32 BE ct_tag_len][ct||tag]
bool aes_gcm_encrypt_framed(const uint8_t key16[kAes128KeySize],
                            const uint8_t* pt, size_t pt_len,
                            std::vector<uint8_t>* out_framed);

bool aes_gcm_decrypt_framed(const uint8_t key16[kAes128KeySize],
                            const uint8_t* framed, size_t framed_len,
                            std::vector<uint8_t>* out_pt);

struct KeyPairP256 {
    uint8_t priv[kP256PrivKeySize];
    uint8_t pub[kP256PubKeySize];
};

/**
 * Cryptographic session for ICCOA CarLink / UCar Auth & Control channel.
 *
 * Build backends:
 *  - Default (stub/Bring-up): Pure C++11 SHA-256 + HKDF-SHA256 with pluggable
 *    ECDH P-256 & AES-128-GCM hooks.
 *  - CARLINK_USE_MBEDTLS=1 (recommended for QNX 6.5.0 static linking):
 *    Hardware-agnostic mbedTLS 2.28 LTS (mbedtls_ecdh + mbedtls_gcm).
 */
class CryptoSession {
public:
    CryptoSession();
    ~CryptoSession();

    // Generate ephemeral NIST P-256 keypair for this handshake
    bool generate_ephemeral_keypair(KeyPairP256* out_kp);

    // Compute ECDH P-256 shared secret and derive bidirectional AES-128-GCM keys via HKDF-SHA256
    bool establish_session_keys(const KeyPairP256& local_kp,
                                const uint8_t* peer_pub, size_t peer_pub_len,
                                const uint8_t* salt, size_t salt_len,
                                std::string* out_pairing_pin);

    bool is_established() const { return established_; }

    // AES-128-GCM Authenticated Encryption (Car -> Phone)
    // Output format: IV(12) || Ciphertext(N) || Tag(16)
    bool encrypt(const uint8_t* plaintext, size_t pt_len,
                 const uint8_t* aad, size_t aad_len,
                 std::vector<uint8_t>* out_packet);

    // AES-128-GCM Authenticated Decryption (Phone -> Car)
    // Input format: IV(12) || Ciphertext(N) || Tag(16)
    bool decrypt(const uint8_t* packet, size_t pkt_len,
                 const uint8_t* aad, size_t aad_len,
                 std::vector<uint8_t>* out_plaintext);

    // Compute AuthConfirm proof HMAC(auth_key, "ICCOA-CARLINK-AUTH-CONFIRM" || salt)
    void compute_auth_confirm(const uint8_t* salt, size_t salt_len,
                              uint8_t out_mac[kSha256Size]) const;

    void reset();

private:
    bool    established_;
    uint8_t tx_key_[kAes128KeySize];
    uint8_t rx_key_[kAes128KeySize];
    uint8_t auth_key_[kSha256Size];
    uint8_t iv_base_tx_[4];
    uint64_t tx_counter_;
};

} // namespace crypto
} // namespace carlink
