#pragma once

#include <botan/spake2p.h>

#include <array>
#include <cstdint>
#include <string_view>

namespace near_transfer {

// All hashes are the SHA-256 of the DER-encoded SubjectPublicKeyInfo.
struct PairingBinding {
    std::array<std::uint8_t, 32> phone_key;
    std::array<std::uint8_t, 32> desktop_key;
    std::array<std::uint8_t, 32> attempt_nonce;
    std::array<std::uint8_t, 32> tls_exporter;
};

Botan::SPAKE2p::ProverContext phone_pairing(std::string_view six_digit_code,
                                         const PairingBinding& binding);
Botan::SPAKE2p::VerifierContext desktop_pairing(std::string_view six_digit_code,
                                              const PairingBinding& binding,
                                              Botan::RandomNumberGenerator& random);

} // namespace near_transfer
