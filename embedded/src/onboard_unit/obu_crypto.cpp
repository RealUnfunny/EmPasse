#include "obu_crypto.h"

#include "obu_config.h"
#include "obu_control_block.h"

#include <cstring>

#if __has_include("aes/esp_aes.h")
#include "aes/esp_aes.h"
#define OBU_HAS_ESP_AES 1
#define OBU_HAS_MBEDTLS 0
#elif __has_include("mbedtls/aes.h")
#include "mbedtls/aes.h"
#define OBU_HAS_ESP_AES 0
#define OBU_HAS_MBEDTLS 1
#else
#define OBU_HAS_ESP_AES 0
#define OBU_HAS_MBEDTLS 0
#endif

namespace obu
{

#if OBU_HAS_ESP_AES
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

    void AesEncryptor::encryptBlock(uint8_t outCipher[16], uint32_t nonce,
                                    uint8_t emergencyState, uint8_t severityLevel,
                                    uint8_t activePatient) const
    {
        uint8_t plain[16];
        buildControlPlaintext(kAuthSalt, nonce, emergencyState, severityLevel, plain);
        plain[10] = activePatient;
        // Mode 1 = encrypt (matches MBEDTLS_AES_ENCRYPT / ESP_AES_ENCRYPT)
        esp_aes_crypt_ecb(&impl_->ctx, 1, plain, outCipher);
    }

    void buildEncryptedControlBlock(uint8_t outCipher[16], const uint8_t key[16],
                                    uint32_t nonce, uint8_t emergencyState,
                                    uint8_t severityLevel)
    {
        AesEncryptor enc(key);
        enc.encryptBlock(outCipher, nonce, emergencyState, severityLevel);
    }

    bool aesSelfTest(const uint8_t key[16], uint32_t nonce, uint8_t outCipher[16])
    {
        buildEncryptedControlBlock(outCipher, key, nonce, 1, 1);

        uint8_t plain[16];
        esp_aes_context aes;
        esp_aes_init(&aes);
        esp_aes_setkey(&aes, key, 128);
        // Mode 0 = decrypt
        esp_aes_crypt_ecb(&aes, 0, outCipher, plain);
        esp_aes_free(&aes);

        return std::memcmp(plain, kAuthSalt, 4) == 0 &&
               std::memcmp(&plain[11], "GCOR1", 5) == 0;
    }
#elif OBU_HAS_MBEDTLS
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

    void AesEncryptor::encryptBlock(uint8_t outCipher[16], uint32_t nonce,
                                    uint8_t emergencyState, uint8_t severityLevel,
                                    uint8_t activePatient) const
    {
        uint8_t plain[16];
        buildControlPlaintext(kAuthSalt, nonce, emergencyState, severityLevel, plain);
        plain[10] = activePatient;
        mbedtls_aes_crypt_ecb(&impl_->ctx, MBEDTLS_AES_ENCRYPT, plain, outCipher);
    }

    void buildEncryptedControlBlock(uint8_t outCipher[16], const uint8_t key[16],
                                    uint32_t nonce, uint8_t emergencyState,
                                    uint8_t severityLevel)
    {
        AesEncryptor enc(key);
        enc.encryptBlock(outCipher, nonce, emergencyState, severityLevel);
    }

    bool aesSelfTest(const uint8_t key[16], uint32_t nonce, uint8_t outCipher[16])
    {
        buildEncryptedControlBlock(outCipher, key, nonce, 1, 1);

        uint8_t plain[16];
        mbedtls_aes_context aes;
        mbedtls_aes_init(&aes);
        mbedtls_aes_setkey_dec(&aes, key, 128);
        mbedtls_aes_crypt_ecb(&aes, MBEDTLS_AES_DECRYPT, outCipher, plain);
        mbedtls_aes_free(&aes);

        return std::memcmp(plain, kAuthSalt, 4) == 0 &&
               std::memcmp(&plain[11], "GCOR1", 5) == 0;
    }
#endif

} // namespace obu
