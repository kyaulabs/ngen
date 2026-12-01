#pragma once
#include "core/values.hpp"
#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <span>

namespace ngen::net {

// A trusted launcher supplies the root and signs the endpoint's public GNS
// certificate request out of band. The callback is used only during startup;
// return the signed leaf size or zero on failure. GNS retains its private key.
// The trusted launcher must authorize the identity it signs; requests only
// supply public key material. No account service is provided by this adapter.
struct Credentials {
    using IssueLeaf = std::function<std::size_t(std::span<const unsigned char> request,
                                                std::span<unsigned char> leaf)>;
    std::array<unsigned char, 32> root_public_key;
    IssueLeaf issue_leaf;
};
inline constexpr std::uint32_t application_id =
    0x4e47454e; // Private fixture scope, not a Steam AppID.
inline constexpr std::size_t connection_capacity = 32;

struct ListenerStatus {
    std::size_t pending{}, active{};
    std::uint64_t admitted{}, refused{}, full{}, expired{};
};
enum class ClientStatus : std::uint8_t { pending, admitted, closed };

// Development transport: IPv4 loopback only, single owner thread and one
// endpoint per process. Poll drives admission and expiry; there's no game I/O.
class Listener {
  public:
    [[nodiscard]] static Result<std::unique_ptr<Listener>>
    open(const Credentials &credentials, std::uint16_t port,
         std::span<const std::uint64_t> approved_clients, std::size_t capacity);
    ~Listener();
    [[nodiscard]] ListenerStatus poll();

  private:
    struct Impl;
    explicit Listener(std::unique_ptr<Impl> impl);
    std::unique_ptr<Impl> impl_;
};

class Client {
  public:
    [[nodiscard]] static Result<std::unique_ptr<Client>>
    connect(const Credentials &credentials, std::uint16_t port, std::uint64_t expected_server);
    ~Client();
    [[nodiscard]] ClientStatus poll();

  private:
    struct Impl;
    explicit Client(std::unique_ptr<Impl> impl);
    std::unique_ptr<Impl> impl_;
};
} // namespace ngen::net
