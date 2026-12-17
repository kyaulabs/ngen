#pragma once
#include "server/pilot_authority.hpp"

namespace ngen::server {
// The last applied command can belong to the fighter even when the post-step
// snapshot grants control back to the carrier. Sequence numbers are per lease.
struct FighterTick {
    struct Applied {
        pilot::Lease lease;
        pilot::Receipt receipt;
    };
    std::optional<pilot::Snapshot> snapshot;
    std::optional<Applied> applied;
};

// One owner thread and one buffered world. The host supplies a unique authority
// instance and Peer from its authenticated listener, never from the client.
// Serialize loss, switch and disconnect at the tick barrier. Every accepted
// action fences the preceding lease and cancels any staged next-tick input.
class FighterAuthority {
  public:
    enum class Action : std::uint8_t { deploy, fighter, carrier, recall };
    [[nodiscard]] static Result<std::unique_ptr<FighterAuthority>>
    create(Seat carrier, AuthorityInstance instance, std::uint64_t fighter);
    [[nodiscard]] Result<pilot::Snapshot> grant(net::Peer peer);
    void revoke(net::Peer peer);
    // Host loss event, never a peer command. Match the actual deployed generation.
    [[nodiscard]] Result<std::monostate> destroy(physics::BodyId body);
    [[nodiscard]] Result<pilot::Snapshot> request(net::Peer peer, pilot::Lease expected,
                                                  Action action);
    [[nodiscard]] std::optional<pilot::Receipt> submit(net::Peer peer,
                                                       std::span<const unsigned char> frame);
    [[nodiscard]] Result<FighterTick> step();
    [[nodiscard]] std::optional<flight::Snapshot> state(std::uint64_t vessel) const;

  private:
    FighterAuthority(Seat seat, AuthorityInstance instance, std::uint64_t fighter,
                     std::unique_ptr<physics::World> world, physics::BodyId body);
    [[nodiscard]] std::optional<Error> unavailable() const;
    [[nodiscard]] physics::BodyState live(physics::BodyId id) const;
    [[nodiscard]] pilot::Snapshot publish() const;
    [[nodiscard]] bool within(double metres) const;
    void transfer(std::uint64_t vessel);
    const std::thread::id owner_{std::this_thread::get_id()};
    const Seat seat_;
    const AuthorityInstance instance_;
    const std::uint64_t fighter_;
    std::unique_ptr<physics::World> world_;
    physics::BodyId carrier_body_, fighter_body_{};
    net::Peer peer_{};
    std::uint64_t last_admission_{};
    pilot::Lease lease_{};
    std::optional<pilot::Input> pending_;
    std::uint64_t applied_{};
    bool fighter_lost_{}, closed_{};
};
} // namespace ngen::server
