#include "rsu_crypto.h"

#include <cstring>

#if __has_include("aes/esp_aes.h")
#include "aes/esp_aes.h"
#define RSU_HAS_ESP_AES 1
#define RSU_HAS_MBEDTLS 0
#elif __has_include("mbedtls/aes.h")
#include "mbedtls/aes.h"
#define RSU_HAS_ESP_AES 0
#define RSU_HAS_MBEDTLS 1
#else
#define RSU_HAS_ESP_AES 0
#define RSU_HAS_MBEDTLS 0
#endif

namespace rsu
{

    bool isReplayNonce(uint32_t incomingNonce, uint32_t lastValidNonce)
    {
        if (incomingNonce > lastValidNonce)
        {
            return false;
        }
        // Allow OBU reboot reset when nonce restarts near kInitialNonce (1000..1050)
        // after a prior session had advanced past 1050.
        if (incomingNonce >= 1000 && incomingNonce <= 1050 && lastValidNonce > 1050)
        {
            return false;
        }
        return true;
    }

    bool isReplayNonce(uint32_t incomingNonce, uint32_t lastValidNonce,
                       uint32_t nowMs, uint32_t lastAnyValidRxMs)
    {
        if (lastValidNonce == 0 || incomingNonce > lastValidNonce)
        {
            return false;
        }
        const bool streamTimedOut = (nowMs - lastAnyValidRxMs) > 1500;
        if (streamTimedOut)
        {
            return false;
        }
        return isReplayNonce(incomingNonce, lastValidNonce);
    }

    bool verifyControlPlaintext(const uint8_t plain[16], uint32_t expectedNonce,
                                uint8_t &outEmergencyState)
    {
        if (std::memcmp(plain, kAuthSalt, 4) != 0)
        {
            return false;
        }
        if (std::memcmp(&plain[11], "GCOR1", 5) != 0)
        {
            return false;
        }

        const uint32_t embeddedNonce = (static_cast<uint32_t>(plain[4]) << 24) |
                                       (static_cast<uint32_t>(plain[5]) << 16) |
                                       (static_cast<uint32_t>(plain[6]) << 8) |
                                       static_cast<uint32_t>(plain[7]);
        if (embeddedNonce != expectedNonce)
        {
            return false;
        }

        outEmergencyState = plain[8];
        return true;
    }

#if RSU_HAS_ESP_AES
    struct AesDecryptor::Impl
    {
        esp_aes_context ctx;
    };

    AesDecryptor::AesDecryptor(const uint8_t key[16]) : impl_(new Impl())
    {
        esp_aes_init(&impl_->ctx);
        esp_aes_setkey(&impl_->ctx, key, 128);
    }

    AesDecryptor::~AesDecryptor()
    {
        if (impl_)
        {
            esp_aes_free(&impl_->ctx);
            delete impl_;
            impl_ = nullptr;
        }
    }

    bool AesDecryptor::decryptAndVerify(const EncryptedPerimeterPacket &pkt,
                                        uint32_t &lastValidNonce,
                                        uint32_t &lastAnyValidRxMs,
                                        uint32_t nowMs,
                                        uint32_t &droppedReplayCount,
                                        uint8_t &outEmergencyState) const
    {
        if (isReplayNonce(pkt.rolling_nonce, lastValidNonce, nowMs, lastAnyValidRxMs))
        {
            droppedReplayCount++;
            return false;
        }

        uint8_t plain[16];
        // Mode 0 = decrypt (matches MBEDTLS_AES_DECRYPT / ESP_AES_DECRYPT)
        esp_aes_crypt_ecb(&impl_->ctx, 0, pkt.cipher_block, plain);

        if (!verifyControlPlaintext(plain, pkt.rolling_nonce, outEmergencyState))
        {
            return false;
        }

        lastValidNonce = pkt.rolling_nonce;
        lastAnyValidRxMs = nowMs;
        return true;
    }

    bool AesDecryptor::decryptAndVerifyRelay(const EncryptedPerimeterPacket &pkt,
                                             uint8_t &outEmergencyState,
                                             uint8_t &outSenderType) const
    {
        uint8_t plain[16];
        esp_aes_crypt_ecb(&impl_->ctx, 0, pkt.cipher_block, plain);

        if (!verifyControlPlaintext(plain, pkt.rolling_nonce, outEmergencyState))
        {
            return false;
        }
        outSenderType = plain[10];
        return true;
    }

    struct AesEncryptor::Impl
    {
        esp_aes_context ctx;
    };

    AesEncryptor::AesEncryptor(const uint8_t key[16]) : impl_(new Impl())
    {
        esp_aes_init(&impl_->ctx);
        esp_aes_setkey(&impl_->ctx, key, 128);
    }

    AesEncryptor::~AesEncryptor()
    {
        if (impl_)
        {
            esp_aes_free(&impl_->ctx);
            delete impl_;
            impl_ = nullptr;
        }
    }

    void AesEncryptor::encryptRelayBlock(uint8_t outCipher[16], uint32_t nonce, uint8_t emergState) const
    {
        uint8_t plain[16] = {};
        std::memcpy(&plain[0], kAuthSalt, 4);
        plain[4] = static_cast<uint8_t>((nonce >> 24) & 0xFF);
        plain[5] = static_cast<uint8_t>((nonce >> 16) & 0xFF);
        plain[6] = static_cast<uint8_t>((nonce >> 8) & 0xFF);
        plain[7] = static_cast<uint8_t>(nonce & 0xFF);
        plain[8] = emergState;
        plain[9] = 4;
        plain[10] = 0x02; // 0x02 = RSU-to-NRSU Signal Relay
        std::memcpy(&plain[11], "GCOR1", 5);
        // Mode 1 = encrypt (matches MBEDTLS_AES_ENCRYPT / ESP_AES_ENCRYPT)
        esp_aes_crypt_ecb(&impl_->ctx, 1, plain, outCipher);
    }
#elif RSU_HAS_MBEDTLS
    struct AesDecryptor::Impl
    {
        mbedtls_aes_context ctx;
    };

    AesDecryptor::AesDecryptor(const uint8_t key[16]) : impl_(new Impl())
    {
        mbedtls_aes_init(&impl_->ctx);
        mbedtls_aes_setkey_dec(&impl_->ctx, key, 128);
    }

    AesDecryptor::~AesDecryptor()
    {
        if (impl_)
        {
            mbedtls_aes_free(&impl_->ctx);
            delete impl_;
            impl_ = nullptr;
        }
    }

    bool AesDecryptor::decryptAndVerify(const EncryptedPerimeterPacket &pkt,
                                        uint32_t &lastValidNonce,
                                        uint32_t &lastAnyValidRxMs,
                                        uint32_t nowMs,
                                        uint32_t &droppedReplayCount,
                                        uint8_t &outEmergencyState) const
    {
        if (isReplayNonce(pkt.rolling_nonce, lastValidNonce, nowMs, lastAnyValidRxMs))
        {
            droppedReplayCount++;
            return false;
        }

        uint8_t plain[16];
        mbedtls_aes_crypt_ecb(&impl_->ctx, MBEDTLS_AES_DECRYPT, pkt.cipher_block, plain);

        if (!verifyControlPlaintext(plain, pkt.rolling_nonce, outEmergencyState))
        {
            return false;
        }

        lastValidNonce = pkt.rolling_nonce;
        lastAnyValidRxMs = nowMs;
        return true;
    }

    bool AesDecryptor::decryptAndVerifyRelay(const EncryptedPerimeterPacket &pkt,
                                             uint8_t &outEmergencyState,
                                             uint8_t &outSenderType) const
    {
        uint8_t plain[16];
        mbedtls_aes_crypt_ecb(&impl_->ctx, MBEDTLS_AES_DECRYPT, pkt.cipher_block, plain);

        if (!verifyControlPlaintext(plain, pkt.rolling_nonce, outEmergencyState))
        {
            return false;
        }
        outSenderType = plain[10];
        return true;
    }

    struct AesEncryptor::Impl
    {
        mbedtls_aes_context ctx;
    };

    AesEncryptor::AesEncryptor(const uint8_t key[16]) : impl_(new Impl())
    {
        mbedtls_aes_init(&impl_->ctx);
        mbedtls_aes_setkey_enc(&impl_->ctx, key, 128);
    }

    AesEncryptor::~AesEncryptor()
    {
        if (impl_)
        {
            mbedtls_aes_free(&impl_->ctx);
            delete impl_;
            impl_ = nullptr;
        }
    }

    void AesEncryptor::encryptRelayBlock(uint8_t outCipher[16], uint32_t nonce, uint8_t emergState) const
    {
        uint8_t plain[16] = {};
        std::memcpy(&plain[0], kAuthSalt, 4);
        plain[4] = static_cast<uint8_t>((nonce >> 24) & 0xFF);
        plain[5] = static_cast<uint8_t>((nonce >> 16) & 0xFF);
        plain[6] = static_cast<uint8_t>((nonce >> 8) & 0xFF);
        plain[7] = static_cast<uint8_t>(nonce & 0xFF);
        plain[8] = emergState;
        plain[9] = 4;
        plain[10] = 0x02; // 0x02 = RSU-to-NRSU Signal Relay
        std::memcpy(&plain[11], "GCOR1", 5);
        mbedtls_aes_crypt_ecb(&impl_->ctx, MBEDTLS_AES_ENCRYPT, plain, outCipher);
    }
#endif

} // namespace rsu
