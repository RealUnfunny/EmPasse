#pragma once

#include "rsu_config.h"

#include <cstdint>

namespace rsu
{

    // Anti-replay check: rejects nonces <= lastValidNonce unless the stream
    // timed out (> 1500ms since lastAnyValidRxMs) or OBU rebooted into [1000..1050].
    bool isReplayNonce(uint32_t incomingNonce, uint32_t lastValidNonce);
    bool isReplayNonce(uint32_t incomingNonce, uint32_t lastValidNonce,
                       uint32_t nowMs, uint32_t lastAnyValidRxMs);

    // Validates a decrypted 16-byte control block against kAuthSalt, "GCOR1"
    // signature, and expectedNonce. On success, sets outEmergencyState.
    bool verifyControlPlaintext(const uint8_t plain[16], uint32_t expectedNonce,
                                uint8_t &outEmergencyState);

    // Reusable AES-128-ECB decryptor that caches the expanded decryption key
    // schedule across packets.
    class AesDecryptor
    {
    public:
        explicit AesDecryptor(const uint8_t key[16]);
        ~AesDecryptor();

        AesDecryptor(const AesDecryptor &) = delete;
        AesDecryptor &operator=(const AesDecryptor &) = delete;

        bool decryptAndVerify(const EncryptedPerimeterPacket &pkt,
                              uint32_t &lastValidNonce,
                              uint32_t &lastAnyValidRxMs,
                              uint32_t nowMs,
                              uint32_t &droppedReplayCount,
                              uint8_t &outEmergencyState) const;

        // Verifies an AES-128-ECB encrypted packet without OBU nonce replay tracking
        // (used for RSU/NRSU relay packets where sender nonces come from peers).
        bool decryptAndVerifyRelay(const EncryptedPerimeterPacket &pkt,
                                   uint8_t &outEmergencyState,
                                   uint8_t &outSenderType) const;

    private:
        struct Impl;
        Impl *impl_;
    };

    // Reusable AES-128-ECB encryptor for RSU-to-NRSU signal relay packets.
    class AesEncryptor
    {
    public:
        explicit AesEncryptor(const uint8_t key[16]);
        ~AesEncryptor();

        AesEncryptor(const AesEncryptor &) = delete;
        AesEncryptor &operator=(const AesEncryptor &) = delete;

        void encryptRelayBlock(uint8_t outCipher[16], uint32_t nonce, uint8_t emergState) const;

    private:
        struct Impl;
        Impl *impl_;
    };

} // namespace rsu
