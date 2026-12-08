#include "../src/secure_channel.hpp"
#include "../src/secure_pairing.hpp"

#include <botan/auto_rng.h>
#include <botan/ecdsa.h>
#include <botan/hex.h>

#include <algorithm>
#include <cstdlib>
#include <iostream>
#include <stdexcept>

namespace {
using Bytes = std::vector<std::uint8_t>;
using near_transfer::PairingBinding;
constexpr std::string_view test_code = "042519";

void check(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

// The fixed prefix supplies only the published scalar. Any blinding draws use the OS RNG.
class VectorRandom final : public Botan::RandomNumberGenerator {
public:
    explicit VectorRandom(Bytes prefix) : prefix_(std::move(prefix)) {}
    bool accepts_input() const override { return false; }
    std::string name() const override { return "RFC vector"; }
    bool is_seeded() const override { return true; }
    void clear() override { offset_ = prefix_.size(); }

private:
    void fill_bytes_with_input(std::span<std::uint8_t> out, std::span<const std::uint8_t>) override {
        const auto count = std::min(out.size(), prefix_.size() - offset_);
        std::copy_n(prefix_.begin() + offset_, count, out.begin());
        offset_ += count;
        random_.randomize(out.subspan(count));
    }

    Botan::AutoSeeded_RNG random_;
    Bytes prefix_;
    std::size_t offset_ = 0;
};

void official_vector() {
    using namespace Botan::SPAKE2p;
    using Botan::hex_decode;
    const auto parameters = SystemParameters::rfc9383_p256_sha256();
    const auto w0 = hex_decode("bb8e1bbcf3c48f62c08db243652ae55d3e5586053fca77102994f23ad95491b3");
    const auto w1 = hex_decode("7e945f34d78785b8a3ef44d0df5a1a97d6b3b460409a345ca7830387a74b1dba");
    const auto uid = hex_decode("636c69656e74");
    const auto vid = hex_decode("736572766572");
    const auto context = hex_decode("5350414b45322b2d503235362d5348413235362d484b44462d5348413235362d484d41432d534841323536205465737420566563746f7273");
    const auto secret = ProverSecret::from_prehashed(Botan::EC_Scalar::deserialize(parameters.group(), w0).value(),
                                                    Botan::EC_Scalar::deserialize(parameters.group(), w1).value());
    Botan::AutoSeeded_RNG random;
    ProverContext prover(parameters, secret, uid, vid, context);
    VerifierContext verifier(parameters, secret.registration_record(random), uid, vid, context);
    VectorRandom x(hex_decode("d1232c8e8693d02368976c174e2088851b8365d0d79a9eee709c6a05a2fad539"));
    VectorRandom y(hex_decode("717a72348a182085109c8d3917d6c43d59b224dc6a7fc4f0483232fa6516d8b3"));
    const auto share = prover.generate_message(x);
    check(Botan::hex_encode(share, false) == "04ef3bd051bf78a2234ec0df197f7828060fe9856503579bb1733009042c15c0c1de127727f418b5966afadfdd95a6e4591d171056b333dab97a79c7193e341727", "RFC 9383 shareP");
    const auto confirmation = prover.process_message(verifier.process_message(share, y), random);
    check(Botan::hex_encode(confirmation, false) == "926cc713504b9b4d76c9162ded04b5493e89109f6d89462cd33adc46fda27527", "RFC 9383 confirmP");
    verifier.verify_confirmation(confirmation);
    check(Botan::hex_encode(verifier.shared_secret(), false) == "0c5f8ccd1413423a54f6c1fb26ff01534a87f893779c6e68666d772bfd91f3e7", "RFC 9383 shared key");
    check(prover.shared_secret() == verifier.shared_secret(), "RFC 9383 two-way confirmation");
}

void reject_mismatched_pairing() {
    Botan::AutoSeeded_RNG random;
    PairingBinding shared{};
    random.randomize(shared.tls_exporter);
    random.randomize(shared.attempt_nonce);
    random.randomize(shared.phone_key);
    random.randomize(shared.desktop_key);
    for (const bool wrong_code : {true, false}) {
        auto altered = shared;
        if (!wrong_code) altered.tls_exporter[0] ^= 1;
        auto phone = near_transfer::phone_pairing(wrong_code ? "042518" : test_code, altered);
        auto desktop = near_transfer::desktop_pairing(test_code, shared, random);
        const auto response = desktop.process_message(phone.generate_message(random), random);
        try {
            phone.process_message(response, random);
        } catch (const Botan::Invalid_Authentication_Tag&) {
            continue;
        }
        throw std::runtime_error("Mismatched pairing was accepted");
    }
}

std::shared_ptr<Botan::Private_Key> fixture_key(bool desktop, bool replaced = false) {
    const auto group = Botan::EC_Group::from_name("secp256r1");
    std::array<std::uint8_t, 32> secret{};
    secret.back() = desktop ? (replaced ? 3 : 2) : 1;
    return std::make_shared<Botan::ECDSA_PrivateKey>(group, Botan::EC_Scalar::deserialize(group, secret).value());
}

Bytes receive(near_transfer::SecureChannel& channel, std::size_t length) {
    Bytes output(length);
    channel.receive(output);
    return output;
}

void connected_probe(const Connection& connection, bool server, bool replace_identity) {
    using namespace near_transfer;
    Botan::AutoSeeded_RNG random;
    auto identity = fixture_key(server, replace_identity);
    const auto expected = fingerprint(*fixture_key(!server));
    SecureChannel channel(connection, server ? TlsRole::desktop : TlsRole::phone, identity,
                          [&](const KeyFingerprint& key) { return key == expected; });
    PairingBinding binding{};
    binding.phone_key = server ? channel.peer() : fingerprint(*identity);
    binding.desktop_key = server ? fingerprint(*identity) : channel.peer();
    binding.tls_exporter = channel.pairing_exporter();
    const auto parameters = Botan::SPAKE2p::SystemParameters::rfc9383_p256_sha256();
    const auto share = parameters.share_size();
    const auto mac = parameters.confirmation_size();
    if (server) {
        random.randomize(binding.attempt_nonce);
        channel.send(binding.attempt_nonce);
        auto verifier = desktop_pairing(test_code, binding, random);
        channel.send(verifier.process_message(receive(channel, share), random));
        verifier.verify_confirmation(receive(channel, mac));
        const std::array<std::uint8_t, 1> accepted{1};
        channel.send(accepted);
    } else {
        channel.receive(binding.attempt_nonce);
        auto prover = phone_pairing(test_code, binding);
        channel.send(prover.generate_message(random));
        channel.send(prover.process_message(receive(channel, share + mac), random));
        check(receive(channel, 1).front() == 1, "missing final confirmation");
    }
    std::cout << "TLS 1.3 pinned keys and SPAKE2+ mutual confirmation passed" << std::endl;
}
void socket_probe(bool server, unsigned port, bool replace_identity = false) {
    const Socket socket_id = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    check(socket_id != invalid_socket, "open loopback socket");
    Connection socket_owner(socket_id);
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    address.sin_port = htons(static_cast<std::uint16_t>(port));
    if (!server) {
        check(connect(socket_id, reinterpret_cast<sockaddr*>(&address), sizeof address) == 0, "connect probe client");
        connected_probe(socket_owner, false, false);
        return;
    }
    check(bind(socket_id, reinterpret_cast<sockaddr*>(&address), sizeof address) == 0, "bind probe server");
    check(listen(socket_id, 1) == 0, "listen probe server");
#ifdef _WIN32
    int size = sizeof address;
#else
    socklen_t size = sizeof address;
#endif
    check(getsockname(socket_id, reinterpret_cast<sockaddr*>(&address), &size) == 0, "get probe address");
    std::cout << ntohs(address.sin_port) << std::endl;
    const Socket peer = accept(socket_id, nullptr, nullptr);
    check(peer != invalid_socket, "accept probe peer");
    Connection remote(peer);
    connected_probe(remote, true, replace_identity);
}
} // namespace

int main(int argc, char* argv[]) try {
#ifdef _WIN32
    WSADATA winsock{};
    check(WSAStartup(MAKEWORD(2, 2), &winsock) == 0, "start Winsock");
#endif
    if (argc == 1) {
        official_vector();
        reject_mismatched_pairing();
        std::cout << "RFC 9383 vector, wrong PIN and channel binding tests passed\n";
    } else if (argc == 2 && std::string_view(argv[1]) == "server") {
        socket_probe(true, 0);
    } else if (argc == 2 && std::string_view(argv[1]) == "server-replaced") {
        socket_probe(true, 0, true);
    } else if (argc == 3 && std::string_view(argv[1]) == "client") {
        const auto port = parse_number(argv[2]);
        check(port && *port > 0 && *port <= 65535, "invalid probe port");
        socket_probe(false, static_cast<unsigned>(*port));
    } else {
        throw std::runtime_error("Use no arguments, server or client PORT");
    }
    return EXIT_SUCCESS;
} catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return EXIT_FAILURE;
}
