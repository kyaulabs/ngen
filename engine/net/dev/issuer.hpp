#pragma once
#include "net/transport/session.hpp"
#include <chrono>

namespace ngen::net::dev {
struct Subject {
    EndpointRole role{};
    std::uint64_t identity{};
    bool operator==(const Subject &) const = default;
};

// Ephemeral loopback development root. Create and use it on the trusted
// launcher's owner thread; do not construct it before forking endpoints.
// Only public root bytes, public requests and signed leaves cross that boundary.
class Issuer {
  public:
    static constexpr auto maximum_lifetime = std::chrono::seconds{300};
    static constexpr std::size_t maximum_subjects = connection_capacity + 1;
    static constexpr std::size_t request_capacity = 512;
    static constexpr std::size_t leaf_capacity = 256;
    // Copy a nonempty allowlist: at most one server and connection_capacity clients.
    [[nodiscard]] static Result<std::unique_ptr<Issuer>> create(std::span<const Subject> approved);
    ~Issuer();
    Issuer(const Issuer &) = delete;
    Issuer &operator=(const Issuer &) = delete;
    [[nodiscard]] std::array<unsigned char, 32> root_public_key() const;
    // The launcher chooses the subject from its authorization of the endpoint,
    // never from endpoint-controlled data. The request supplies only the generated
    // public key. No private key is returned. On failure, leaf is unchanged.
    [[nodiscard]] Result<std::size_t> issue(Subject subject, std::span<const unsigned char> request,
                                            std::span<unsigned char> leaf,
                                            std::chrono::seconds lifetime = maximum_lifetime) const;

  private:
    struct Impl;
    explicit Issuer(std::unique_ptr<Impl> impl);
    std::unique_ptr<Impl> impl_;
};
} // namespace ngen::net::dev
