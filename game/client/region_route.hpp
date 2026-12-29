#pragma once
#include "client/prediction/pilot.hpp"
#include "net/replication/channel.hpp"
#include <algorithm>
#include <utility>

namespace ngen::client {
// Trusted coordinator decision, not a wire header. Bind one authenticated
// connection to this value and retain its origin with any deferred deliveries.
struct RegionOwner {
    std::uint64_t region{}, epoch{}, server{}, instance{};
    Tick cut;
    bool operator==(const RegionOwner &) const = default;
};

// One pilot, one owner thread. The caller pins the server at connect and
// supplies the seat from the authorized roster, never from a snapshot.
class RegionRoute {
  public:
    struct Seat {
        std::uint64_t region{}, vessel{};
    };
    explicit RegionRoute(Seat seat) : seat_(seat), channel_(seat.vessel) {}

    // Install both baselines from the new admission or neither. Never borrow
    // the previous channel's delta base, even at the same completed tick.
    [[nodiscard]] Result<net::replication::Feedback>
    admit(RegionOwner origin, const pilot::Snapshot &state, std::span<const unsigned char> view,
          std::span<const physics::Box> obstacles = {}) {
        if (!origin.region || origin.region != seat_.region || !origin.server ||
            state.lease.vessel != seat_.vessel || state.lease.authority != origin.instance ||
            state.tick != origin.cut || state.applied_sequence)
            return Error::invalid;
        if (origin.epoch <= owner_.epoch || origin.instance <= owner_.instance ||
            origin.cut < channel_.tick() || origin.cut < confirmed_)
            return Error::stale;
        if (prediction_)
            return Error::busy;
        net::replication::Receiver channel(seat_.vessel);
        const auto reply = channel.apply(view);
        if (const auto *error = std::get_if<Error>(&reply))
            return *error;
        if (channel.tick() != origin.cut)
            return Error::stale;
        auto fresh = PilotPrediction::open(state, obstacles);
        if (const auto *error = std::get_if<Error>(&fresh))
            return *error;
        prediction_ = std::get<std::unique_ptr<PilotPrediction>>(std::move(fresh));
        channel_ = channel;
        owner_ = origin;
        confirmed_ = state.tick;
        lease_ = state.lease;
        return reply;
    }
    void pause() { prediction_.reset(); }
    [[nodiscard]] bool current(RegionOwner origin) const { return prediction_ && origin == owner_; }
    [[nodiscard]] net::replication::View view() const { return channel_.view(); }
    [[nodiscard]] Result<net::replication::Feedback> apply(RegionOwner origin,
                                                           std::span<const unsigned char> bytes) {
        if (!current(origin))
            return Error::stale;
        return channel_.apply(bytes);
    }
    // Receipts have no wire lease. Match the captured origin and the caller's
    // outstanding command before it can retire that command or advance the floor.
    [[nodiscard]] bool confirm(RegionOwner origin, const pilot::Receipt &receipt,
                               const pilot::Input &pending) {
        if (!current(origin) || pending.lease != lease_ ||
            receipt != pilot::Receipt{pending.tick, pending.sequence, pilot::Verdict::applied})
            return false;
        confirmed_ = std::max(confirmed_, receipt.tick);
        return true;
    }
    [[nodiscard]] Result<Correction> reconcile(RegionOwner origin, const pilot::Snapshot &state) {
        if (!current(origin))
            return Error::stale;
        auto result = prediction_->reconcile(state);
        if (std::holds_alternative<Correction>(result))
            confirmed_ = std::max(confirmed_, state.tick);
        return result;
    }
    [[nodiscard]] Result<pilot::Input> predict(flight::Pilot intent) {
        if (!prediction_)
            return Error::closed;
        return prediction_->predict(intent);
    }

  private:
    const Seat seat_;
    RegionOwner owner_{};
    Tick confirmed_{};
    pilot::Lease lease_{};
    net::replication::Receiver channel_;
    std::unique_ptr<PilotPrediction> prediction_;
};
} // namespace ngen::client
