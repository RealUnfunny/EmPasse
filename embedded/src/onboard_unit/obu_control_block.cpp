#include "obu_control_block.h"

#include <cstring>

namespace obu
{

    void buildControlPlaintext(const uint8_t salt[4], uint32_t nonce,
                               uint8_t emergencyState, uint8_t out[16])
    {
        buildControlPlaintext(salt, nonce, emergencyState, 0x01, out);
    }

    void buildControlPlaintext(const uint8_t salt[4], uint32_t nonce,
                               uint8_t emergencyState, uint8_t severityLevel,
                               uint8_t out[16])
    {
        std::memset(out, 0, 16);
        std::memcpy(&out[0], salt, 4);

        out[4] = static_cast<uint8_t>((nonce >> 24) & 0xFF);
        out[5] = static_cast<uint8_t>((nonce >> 16) & 0xFF);
        out[6] = static_cast<uint8_t>((nonce >> 8) & 0xFF);
        out[7] = static_cast<uint8_t>(nonce & 0xFF);

        out[8] = emergencyState;
        out[9] = severityLevel;
        out[10] = 0x01;

        std::memcpy(&out[11], "GCOR1", 5);
    }

} // namespace obu
