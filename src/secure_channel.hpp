#pragma once

#include "http.hpp"

#include <array>
#include <functional>
#include <memory>
#include <span>

namespace Botan { class Private_Key; class Public_Key; }

namespace near_transfer {

using KeyFingerprint = std::array<std::uint8_t, 32>;
KeyFingerprint fingerprint(const Botan::Public_Key& key);

enum class TlsRole { desktop, phone };

class SecureChannel final {
public:
    using AcceptKey = std::function<bool(const KeyFingerprint&)>;

    // AcceptKey decides whether the peer can complete TLS. An accepted candidate
    // still needs an authorized pairing before accessing files or clipboard data.
    SecureChannel(const Connection& transport, TlsRole role, std::shared_ptr<Botan::Private_Key> identity,
                  AcceptKey accept_key);
    ~SecureChannel();
    SecureChannel(const SecureChannel&) = delete;
    SecureChannel& operator=(const SecureChannel&) = delete;

    const KeyFingerprint& peer() const;
    std::array<std::uint8_t, 32> pairing_exporter() const;
    void send(std::span<const std::uint8_t> data);
    void receive(std::span<std::uint8_t> data);

private:
    struct State;
    std::unique_ptr<State> state_;
};

} // namespace near_transfer
