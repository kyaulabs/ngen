#pragma once
#include "flight/flight.hpp"
#include "net/protocol/pilot.hpp"
#include "net/transport/session.hpp"

namespace ngen::server {
namespace pilot = net::pilot;

struct Seat {
    std::uint64_t identity{}, vessel{};
};
struct AuthorityInstance {
    std::uint64_t value{};
};
struct PilotTick {
    std::optional<pilot::Snapshot> snapshot;
    std::optional<pilot::Receipt> receipt;
};

// One caller-owned flight domain. Only the trusted host grants/revokes a seat
// using a Peer from its authenticated listener, not a value decoded from wire.
class PilotAuthority {
  public:
    [[nodiscard]] static Result<std::unique_ptr<PilotAuthority>>
    create(Seat seat, AuthorityInstance instance, std::span<const physics::Box> obstacles = {});
    [[nodiscard]] Result<pilot::Snapshot> grant(net::Peer peer);
    void revoke(net::Peer peer);
    // One input for the next native tick. Success is reported only by step().
    [[nodiscard]] std::optional<pilot::Receipt> submit(net::Peer peer,
                                                       std::span<const unsigned char> frame);
    [[nodiscard]] Result<PilotTick> step();
    [[nodiscard]] std::optional<pilot::Snapshot> snapshot() const;

  private:
    PilotAuthority(Seat seat, AuthorityInstance instance, std::unique_ptr<flight::Flight> flight);
    [[nodiscard]] pilot::Snapshot publish() const;
    const Seat seat_;
    const AuthorityInstance instance_;
    std::unique_ptr<flight::Flight> flight_;
    net::Peer peer_{};
    std::uint64_t lease_version_{}, applied_{};
    std::optional<pilot::Input> pending_;
    bool closed_{};
};
} // namespace ngen::server
