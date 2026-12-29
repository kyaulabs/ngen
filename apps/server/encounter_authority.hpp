#pragma once
#include "pilot_authority.hpp"
#include "security/encounter.hpp"
#include <thread>
#include <utility>

namespace ngen::server {
// Authored topology, not current motion. Obstacles are borrowed only at open.
struct EncounterField {
    static constexpr std::size_t limit = 4;
    std::array<std::array<double, 3>, 2> starts{{{}, {-24, 0, 0}}};
    std::span<const physics::Box> obstacles{};
};

// One owner and one buffered contact domain. Seat order is player, rival.
// Combat still uses the protected-space fixture; the bystander has no body.
class EncounterAuthority {
  public:
    using Seats = std::array<Seat, 2>;
    using Updates = std::array<PilotTick, 2>;
    // At most 15 direct hull hits (three 100-point hulls) and eight traces.
    static constexpr std::size_t capacity = 24;
    using Digest = std::array<unsigned char, 32>;
    static constexpr std::size_t solver_capacity = 8192;
    static constexpr std::size_t prefix = 4 + 2 * Digest{}.size() + 6 * sizeof(std::uint64_t);
    using Checkpoint = std::array<unsigned char, prefix + 8 + 12 * capacity + solver_capacity>;
    struct Cut {
        Checkpoint bytes{};
        Digest digest{};
    };

    [[nodiscard]] static Result<std::unique_ptr<EncounterAuthority>>
    create(Seats seats, AuthorityInstance instance, EncounterField field = {});
    // Owner-thread copy at a completed boundary. Does not retire control or
    // authorize confirmation: the trusted launcher must retain it first.
    [[nodiscard]] Result<Cut> capture() const;
    // Terminal. Keep the completed tick and latest digest in trusted launcher
    // state, independent of the bytes. Retain the cut until storage confirms it.
    [[nodiscard]] Result<Cut> stop();
    struct Transfer {
        std::uint64_t region{}, epoch{}, id{};
        bool operator==(const Transfer &) const = default;
    };
    struct Migration {
        static constexpr std::size_t metadata =
            4 + 5 * sizeof(std::uint64_t) + 2 * (9 + pilot::InputWire{}.size());
        std::array<unsigned char, metadata + Checkpoint{}.size()> bytes{};
        Digest digest{};
        Tick tick{};
    };
    struct Recovered {
        std::unique_ptr<EncounterAuthority> owner;
        // Source history only. The new world and its controls are independent.
        coordinates::FrameStamp frame;
        std::array<PilotControl::History, 2> pilots{};
    };
    // A valid request is terminal. Finish the shared next tick only if needed.
    [[nodiscard]] Result<Migration> quiesce(Transfer transfer);
    // Same trust and build requirements as restore(). Never install old leases.
    [[nodiscard]] static Result<Recovered> recover(Transfer transfer, Seats seats,
                                                   AuthorityInstance instance, Tick expected,
                                                   const Digest &latest,
                                                   std::span<const unsigned char> payload,
                                                   EncounterField field = {});
    // Trusted, immutable host record only. Require this exact executable,
    // the original ordered field and a strictly increasing launcher instance.
    [[nodiscard]] static Result<std::unique_ptr<EncounterAuthority>>
    restore(Seats seats, AuthorityInstance instance, Tick expected, const Digest &latest,
            std::span<const unsigned char> checkpoint, EncounterField field = {});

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
    struct Contacts {
        bool pair{};
        std::array<bool, 2> obstacle{};
        bool operator==(const Contacts &) const = default;
    };
    [[nodiscard]] Result<Contacts> contacts() const;

  private:
    EncounterAuthority(Seats seats, AuthorityInstance instance,
                       std::unique_ptr<physics::World> world)
        : seats_(seats), instance_(instance), world_(std::move(world)),
          pilots_{PilotControl{seats[0], instance}, PilotControl{seats[1], instance}} {}
    [[nodiscard]] static Result<std::unique_ptr<EncounterAuthority>>
    open(Seats seats, AuthorityInstance instance, Tick tick, EncounterField field,
         std::span<const unsigned char> bytes);
    struct Order {
        Tick tick;
        unsigned char actor{};
        security::Action action;
    };
    [[nodiscard]] Result<Cut> record() const;
    [[nodiscard]] std::size_t index(net::Peer peer) const;
    [[nodiscard]] bool replay(std::span<const unsigned char> history, Tick tick);
    void retire_losses(Updates *updates = nullptr);
    [[nodiscard]] Result<security::Verdict> apply(std::size_t actor, security::Action action);
    const Seats seats_;
    const AuthorityInstance instance_;
    const std::thread::id thread_ = std::this_thread::get_id();
    std::unique_ptr<physics::World> world_;
    std::array<physics::BodyId, 2> bodies_{};
    std::array<physics::BodyId, EncounterField::limit> obstacles_{};
    std::array<PilotControl, 2> pilots_;
    Digest layout_{};
    security::Encounter game_;
    std::array<security::Control, 2> controls_{};
    std::array<Order, capacity> orders_{};
    std::size_t count_{};
    bool closed_{};
};
} // namespace ngen::server
