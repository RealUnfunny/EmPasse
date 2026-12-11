#pragma once

#include <cstdint>

namespace obu
{

    // Builds the plaintext control block that is fed into AES-128-ECB.
    //
    // Layout (16 bytes):
    //   [0..3]   auth salt
    //   [4..7]   rolling nonce, big-endian
    //   [8]      emergency state (0=normal, 1=SOS active, 2=stuck alert)
    //   [9]      severity level (default 0x01, or 1..5)
    //   [10]     protocol version 0x01
    //   [11..15] "GCOR1" signature (5 bytes, no NUL)
    void buildControlPlaintext(const uint8_t salt[4], uint32_t nonce,
                               uint8_t emergencyState, uint8_t out[16]);

    void buildControlPlaintext(const uint8_t salt[4], uint32_t nonce,
                               uint8_t emergencyState, uint8_t severityLevel,
                               uint8_t out[16]);

} // namespace obu
