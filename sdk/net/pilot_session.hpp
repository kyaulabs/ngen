#pragma once
#include "navigation/session.hpp"
#include "net/protocol/pilot.hpp"
#include "net/transport/session.hpp"
#include <optional>

namespace ngen::server {
class PilotAuthority;
}
namespace ngen::client {
class PilotPrediction;
}

namespace ngen::net {
struct PilotSeat {
    std::uint64_t identity{}, vessel{};
    // Exact-next-tick is the default. Only the trusted host selects lookahead.
    std::size_t input_window_ticks{1};
};
struct PilotStep {
    std::optional<pilot::Snapshot> snapshot;
    std::optional<pilot::Receipt> receipt;
};

// One native flight domain on the host owner thread. Grant and revoke using
// Peer values delivered by the same authenticated listener, never wire IDs.
// Copy the static obstacles on open. No client controls game policy or geometry.
class PilotAuthority {
  public:
    static constexpr std::size_t maximum_input_window = 16;
    [[nodiscard]] static Result<std::unique_ptr<PilotAuthority>>
    open(PilotSeat seat, std::span<const navigation::StaticBox> obstacles = {});
    // Planned restart, one vessel without static obstacles. Stop retires the
    // authority and cancels unapplied inputs. Persist the returned bytes before
    // exit; the host owns durable storage, provenance and exclusive startup.
    [[nodiscard]] Result<pilot::Checkpoint> stop();
    // Use only the latest trusted checkpoint after the old process has exited.
    // Supply the independently recorded completed tick and authorized seat.
    // No peer, input, or control lease is restored. A mismatch never starts fresh.
    [[nodiscard]] static Result<std::unique_ptr<PilotAuthority>>
    restore(PilotSeat seat, Tick expected, std::span<const unsigned char> checkpoint);
    ~PilotAuthority();
    PilotAuthority(const PilotAuthority &) = delete;
    PilotAuthority &operator=(const PilotAuthority &) = delete;
    [[nodiscard]] Result<pilot::Snapshot> grant(Peer peer);
    void revoke(Peer peer);
    // An empty return stages input. An applied receipt comes only from step().
    [[nodiscard]] std::optional<pilot::Receipt> submit(Peer peer,
                                                       std::span<const unsigned char> frame);
    // A step beyond pilot::position_limit_metres on any axis returns
    // Error::overflow and closes this authority without a snapshot or receipt.
    [[nodiscard]] Result<PilotStep> step();
    [[nodiscard]] std::optional<pilot::Snapshot> snapshot() const;

  private:
    [[nodiscard]] static Result<std::unique_ptr<PilotAuthority>>
    open_impl(PilotSeat seat, std::span<const navigation::StaticBox> obstacles, Tick expected,
              std::optional<std::span<const unsigned char>> checkpoint);
    explicit PilotAuthority(std::unique_ptr<server::PilotAuthority> authority);
    std::unique_ptr<server::PilotAuthority> authority_;
};

struct Correction {
    std::size_t replayed{}, retired{};
    // Only an equal-tick comparison yields a correction distance.
    std::optional<double> metres;
};

// Presentation on the client owner thread. Supply snapshots only from the
// admitted server on the current connection. Reopen on a new lease or frame.
// Use the authority's static obstacles; open/reconcile accept its position
// envelope, not just the authored obstacle placement range.
class PilotPrediction {
  public:
    static constexpr std::size_t capacity = 64;
    [[nodiscard]] static Result<std::unique_ptr<PilotPrediction>>
    open(const pilot::Snapshot &initial, std::span<const navigation::StaticBox> obstacles = {});
    ~PilotPrediction();
    PilotPrediction(const PilotPrediction &) = delete;
    PilotPrediction &operator=(const PilotPrediction &) = delete;
    [[nodiscard]] Result<pilot::Input> predict(navigation::Pilot intent);
    // Replay is local and never sends packets or duplicates server actions.
    [[nodiscard]] Result<Correction> reconcile(const pilot::Snapshot &snapshot);
    [[nodiscard]] pilot::Snapshot predicted() const;

  private:
    explicit PilotPrediction(std::unique_ptr<client::PilotPrediction> prediction);
    std::unique_ptr<client::PilotPrediction> prediction_;
};
} // namespace ngen::net
