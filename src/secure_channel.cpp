#include "secure_channel.hpp"

#include <botan/auto_rng.h>
#include <botan/credentials_manager.h>
#include <botan/ecdsa.h>
#include <botan/hash.h>
#include <botan/symkey.h>
#include <botan/tls_client.h>
#include <botan/tls_policy.h>
#include <botan/tls_server.h>
#include <botan/tls_session_manager_noop.h>

#include <algorithm>
#include <chrono>
#include <optional>
#include <stdexcept>
#include <vector>

namespace near_transfer {
namespace {

constexpr auto tls_version = Botan::TLS::Protocol_Version::TLS_V13;
constexpr auto key_group = "secp256r1";

bool is_device_key(const Botan::Public_Key& key) {
    const auto* ec = dynamic_cast<const Botan::ECDSA_PublicKey*>(&key);
    return ec && ec->domain() == Botan::EC_Group::from_name(key_group);
}

class DeviceCredentials final : public Botan::Credentials_Manager {
public:
    explicit DeviceCredentials(std::shared_ptr<Botan::Private_Key> identity) : identity_(std::move(identity)) {
        if (!identity_ || !is_device_key(*identity_)) throw std::invalid_argument("Invalid device key");
        public_key_ = identity_->public_key();
    }

private:
    std::shared_ptr<Botan::Public_Key> find_raw_public_key(
        const std::vector<std::string>& key_types, const std::string&, const std::string&) override {
        if (!key_types.empty() && std::ranges::find(key_types, "ECDSA") == key_types.end()) return {};
        return public_key_;
    }

    std::shared_ptr<Botan::Private_Key> private_key_for(const Botan::Public_Key& key, const std::string&,
                                                        const std::string&) override {
        if (key.subject_public_key() != public_key_->subject_public_key()) return {};
        return identity_;
    }

    std::shared_ptr<Botan::Private_Key> identity_;
    std::shared_ptr<Botan::Public_Key> public_key_;
};

class SecurePolicy final : public Botan::TLS::Policy {
    bool allow_tls12() const override { return false; }
    bool require_client_certificate_authentication() const override { return true; }
    std::vector<Botan::TLS::Certificate_Type> accepted_client_certificate_types() const override {
        return {Botan::TLS::Certificate_Type::RawPublicKey};
    }
    std::vector<Botan::TLS::Certificate_Type> accepted_server_certificate_types() const override {
        return {Botan::TLS::Certificate_Type::RawPublicKey};
    }
};

class SocketCallbacks final : public Botan::TLS::Callbacks {
public:
    SocketCallbacks(const Connection& transport, SecureChannel::AcceptKey accept_key)
        : transport_(transport), accept_key_(std::move(accept_key)) {}

    void read(Botan::TLS::Channel& channel) const {
        std::array<char, 4096> bytes;
        const int length = transport_.receive(bytes.data(), static_cast<int>(bytes.size()));
        if (length <= 0) throw std::runtime_error("TLS receive failed");
        channel.received_data({reinterpret_cast<const std::uint8_t*>(bytes.data()), static_cast<std::size_t>(length)});
    }

    std::size_t consume(std::span<std::uint8_t> output) {
        const auto length = std::min(output.size(), buffer_.size() - offset_);
        std::copy_n(buffer_.begin() + offset_, length, output.begin());
        offset_ += length;
        if (offset_ == buffer_.size()) {
            offset_ = 0;
            buffer_.clear();
        }
        return length;
    }

    const KeyFingerprint& peer() const { return peer_.value(); }

private:
    void tls_emit_data(std::span<const std::uint8_t> data) override {
        if (!transport_.send({reinterpret_cast<const char*>(data.data()), data.size()}))
            throw std::runtime_error("TLS send failed");
    }

    void tls_record_received(std::uint64_t, std::span<const std::uint8_t> data) override {
        buffer_.insert(buffer_.end(), data.begin(), data.end());
    }

    void tls_alert(Botan::TLS::Alert alert) override {
        if (alert.is_fatal()) throw std::runtime_error("TLS handshake rejected");
    }

    void tls_verify_raw_public_key(const Botan::Public_Key& key, Botan::Usage_Type,
                                   std::string_view, const Botan::TLS::Policy&) override {
        if (!is_device_key(key)) throw std::runtime_error("Invalid peer key");
        const auto digest = fingerprint(key);
        if (!accept_key_ || !accept_key_(digest)) throw std::runtime_error("Peer identity rejected");
        peer_ = digest;
    }

    const Connection& transport_;
    SecureChannel::AcceptKey accept_key_;
    std::optional<KeyFingerprint> peer_;
    std::vector<std::uint8_t> buffer_;
    std::size_t offset_ = 0;
};

} // namespace

KeyFingerprint fingerprint(const Botan::Public_Key& key) {
    auto hash = Botan::HashFunction::create_or_throw("SHA-256");
    hash->update(key.subject_public_key());
    KeyFingerprint result;
    hash->final(result);
    return result;
}

struct SecureChannel::State {
    std::shared_ptr<SocketCallbacks> io;
    std::unique_ptr<Botan::TLS::Channel> channel;
};

SecureChannel::SecureChannel(const Connection& transport, TlsRole role,
                             std::shared_ptr<Botan::Private_Key> identity, AcceptKey accept_key)
    : state_(std::make_unique<State>()) {
    auto random = std::make_shared<Botan::AutoSeeded_RNG>();
    auto sessions = std::make_shared<Botan::TLS::Session_Manager_Noop>();
    auto credentials = std::make_shared<DeviceCredentials>(std::move(identity));
    auto policy = std::make_shared<SecurePolicy>();
    state_->io = std::make_shared<SocketCallbacks>(transport, std::move(accept_key));
    if (role == TlsRole::desktop) {
        state_->channel = std::make_unique<Botan::TLS::Server>(state_->io, sessions, credentials, policy, random);
    } else {
        state_->channel = std::make_unique<Botan::TLS::Client>(state_->io, sessions, credentials, policy, random,
                                                              Botan::TLS::Server_Information(), tls_version);
    }
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(15);
    while (!state_->channel->is_active()) {
        if (std::chrono::steady_clock::now() >= deadline) throw std::runtime_error("TLS handshake timed out");
        state_->io->read(*state_->channel);
    }
    state_->io->peer();
}

SecureChannel::~SecureChannel() = default;

const KeyFingerprint& SecureChannel::peer() const { return state_->io->peer(); }

std::array<std::uint8_t, 32> SecureChannel::pairing_exporter() const {
    std::array<std::uint8_t, 32> result;
    const auto exported = state_->channel->key_material_export("EXPORTER-NearTransfer-v2-Pairing", "", result.size());
    std::ranges::copy(exported.bits_of(), result.begin());
    return result;
}

void SecureChannel::send(std::span<const std::uint8_t> data) { state_->channel->send(data); }

void SecureChannel::receive(std::span<std::uint8_t> output) {
    while (!output.empty()) {
        const auto received = state_->io->consume(output);
        output = output.subspan(received);
        if (!output.empty()) state_->io->read(*state_->channel);
    }
}

} // namespace near_transfer
