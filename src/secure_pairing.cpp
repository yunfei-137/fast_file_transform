#include "secure_pairing.hpp"

#include <algorithm>
#include <stdexcept>
#include <vector>

namespace near_transfer {
namespace {

std::vector<std::uint8_t> pairing_context(const PairingBinding& binding) {
    constexpr std::string_view label = "NearTransfer v2 SPAKE2+ pairing";
    std::vector<std::uint8_t> transcript(label.begin(), label.end());
    transcript.insert(transcript.end(), binding.attempt_nonce.begin(), binding.attempt_nonce.end());
    transcript.insert(transcript.end(), binding.tls_exporter.begin(), binding.tls_exporter.end());
    return transcript;
}

Botan::SPAKE2p::ProverSecret derive_secret(const Botan::SPAKE2p::SystemParameters& parameters,
                                          std::string_view code, const PairingBinding& binding) {
    if (code.size() != 6 || !std::ranges::all_of(code, [](char digit) {
            return digit >= '0' && digit <= '9';
        })) {
        throw std::invalid_argument("Pairing requires six ASCII digits");
    }
    return Botan::SPAKE2p::ProverSecret::from_password(parameters, code, binding.phone_key,
                                                    binding.desktop_key, binding.attempt_nonce);
}

} // namespace

Botan::SPAKE2p::ProverContext phone_pairing(std::string_view code, const PairingBinding& binding) {
    const auto parameters = Botan::SPAKE2p::SystemParameters::rfc9383_p256_sha256();
    const auto secret = derive_secret(parameters, code, binding);
    return {parameters, secret, binding.phone_key, binding.desktop_key, pairing_context(binding)};
}

Botan::SPAKE2p::VerifierContext desktop_pairing(std::string_view code, const PairingBinding& binding,
                                              Botan::RandomNumberGenerator& random) {
    const auto parameters = Botan::SPAKE2p::SystemParameters::rfc9383_p256_sha256();
    const auto secret = derive_secret(parameters, code, binding);
    return {parameters, secret.registration_record(random), binding.phone_key, binding.desktop_key,
            pairing_context(binding)};
}

} // namespace near_transfer
