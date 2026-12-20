#pragma once
#include "pilot_authority.hpp"
#include "security/encounter.hpp"

namespace ngen::server {
// One owner, two independent free-flight domains and one shared protected-space
// encounter. Seat order is player, rival. The bystander is not controllable.
class EncounterAuthority {
  public:
    using Seats = std::array<Seat, 2>;
    using Updates = std::array<PilotTick, 2>;
    // At most 15 direct hull hits (three 100-point hulls) and eight traces.
    static constexpr std::size_t capacity = 24;
    using Checkpoint =
        std::array<unsigned char, 8 + 2 * pilot::Checkpoint{}.size() + 12 * capacity>;

    using Digest = std::array<unsigned char, 32>;
    struct Cut {
        Checkpoint bytes{};
        Digest digest{};
    };

    [[nodiscard]] static Result<std::unique_ptr<EncounterAuthority>>
    create(Seats seats, AuthorityInstance instance);
    // Terminal. Keep the completed tick and latest digest in trusted launcher
    // state, independent of the bytes. Retain the cut until storage confirms it.
    [[nodiscard]] Result<Cut> stop();
    [[nodiscard]] static Result<std::unique_ptr<EncounterAuthority>>
    restore(Seats seats, AuthorityInstance instance, Tick expected, const Digest &latest,
            std::span<const unsigned char> checkpoint);

    // The listener supplies Peer. Never take the actor or damage from a packet.
    [[nodiscard]] Result<pilot::Snapshot> grant(net::Peer peer);
    void revoke(net::Peer peer);
    [[nodiscard]] std::optional<pilot::Receipt> submit(net::Peer peer,
                                                       std::span<const unsigned char> frame);
    [[nodiscard]] Result<security::Verdict> act(net::Peer peer, pilot::Lease lease, Tick expected,
                                                security::Action action);
    // Flight completes before same-boundary harm. A loss can leave an applied
    // receipt, but never a controllable snapshot or a future flight step.
    [[nodiscard]] Result<Updates> step();
    [[nodiscard]] const security::Encounter &encounter() const { return game_; }

  private:
    EncounterAuthority(Seats seats, AuthorityInstance instance)
        : seats_(seats), instance_(instance) {}
    [[nodiscard]] static Result<std::unique_ptr<EncounterAuthority>>
    open(Seats seats, AuthorityInstance instance, Tick tick, std::span<const unsigned char> bytes);
    struct Order {
        Tick tick;
        unsigned char actor{};
        security::Action action;
    };
    [[nodiscard]] std::size_t index(net::Peer peer) const;
    [[nodiscard]] bool replay(std::span<const unsigned char> history, Tick tick);
    void retire_losses(Updates *updates = nullptr);
    [[nodiscard]] Result<security::Verdict> apply(std::size_t actor, security::Action action);
    const Seats seats_;
    const AuthorityInstance instance_;
    std::array<std::unique_ptr<PilotAuthority>, 2> flights_;
    security::Encounter game_;
    std::array<security::Control, 2> controls_{};
    std::array<Order, capacity> orders_{};
    std::size_t count_{};
    bool closed_{};
};
} // namespace ngen::server
