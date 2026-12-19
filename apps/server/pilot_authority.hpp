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
// Trusted host opt-in; never selected by a client or a wire field.
struct InputWindow {
    static constexpr std::size_t capacity = 16;
    std::size_t ticks{1};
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
    create(Seat seat, AuthorityInstance instance, std::span<const physics::Box> obstacles = {},
           InputWindow window = {});
    // Planned maintenance in empty space. A successful stop retires the owner
    // at its last completed tick, not at the last input offered by a peer.
    [[nodiscard]] Result<pilot::Checkpoint> stop();
    [[nodiscard]] static Result<std::unique_ptr<PilotAuthority>>
    restore(Seat seat, AuthorityInstance instance, Tick expected,
            std::span<const unsigned char> checkpoint, InputWindow window = {});
    [[nodiscard]] Result<pilot::Snapshot> grant(net::Peer peer);
    void revoke(net::Peer peer);
    // One input per tick within the host window (next tick only by default).
    // Success is reported only when step() applies the input.
    [[nodiscard]] std::optional<pilot::Receipt> submit(net::Peer peer,
                                                       std::span<const unsigned char> frame);
    [[nodiscard]] Result<PilotTick> step();
    [[nodiscard]] std::optional<pilot::Snapshot> snapshot() const;

  private:
    PilotAuthority(Seat seat, AuthorityInstance instance, std::unique_ptr<flight::Flight> flight,
                   InputWindow window, bool empty_space);
    [[nodiscard]] pilot::Snapshot publish() const;
    const Seat seat_;
    const AuthorityInstance instance_;
    std::unique_ptr<flight::Flight> flight_;
    net::Peer peer_{};
    std::uint64_t lease_version_{}, applied_{};
    InputWindow window_;
    std::array<std::optional<pilot::Input>, InputWindow::capacity> pending_{};
    const bool empty_space_;
    bool closed_{};
};
} // namespace ngen::server
