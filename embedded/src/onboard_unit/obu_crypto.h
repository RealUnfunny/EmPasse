#pragma once

#include <cstdint>

namespace obu
{

    // Reusable AES-128-ECB encryptor that caches the expanded key schedule
    // across packets instead of re-initializing mbedTLS on every frame.
    class AesEncryptor
    {
    public:
        explicit AesEncryptor(const uint8_t key[16]);
        ~AesEncryptor();

        AesEncryptor(const AesEncryptor &) = delete;
        AesEncryptor &operator=(const AesEncryptor &) = delete;

        void encryptBlock(uint8_t outCipher[16], uint32_t nonce,
                          uint8_t emergencyState, uint8_t severityLevel = 0x01,
                          uint8_t activePatient = 0x01) const;

    private:
        struct Impl;
        Impl *impl_;
    };

    // Encrypts the 16-byte control block with the hardware mbedTLS AES-128-ECB
    // engine.
    void buildEncryptedControlBlock(uint8_t outCipher[16], const uint8_t key[16],
                                    uint32_t nonce, uint8_t emergencyState,
                                    uint8_t severityLevel = 0x01);

    // Encrypts and decrypts a control block, verifying the auth salt and the
    // "GCOR1" signature. Fills outCipher with the generated ciphertext.
    bool aesSelfTest(const uint8_t key[16], uint32_t nonce, uint8_t outCipher[16]);

} // namespace obu
