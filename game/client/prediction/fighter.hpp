#pragma once
#include "flight/camera.hpp"
#include "net/protocol/pilot.hpp"

namespace ngen::client {
// One authenticated subscription. Discard on disconnect or carrier loss.
// Preview reads only precomputed frames; it never changes the input lease.
class FighterView {
  public:
    struct Vessels {
        std::uint64_t carrier, fighter;
    };
    explicit FighterView(Vessels pair) : carrier_(pair.carrier), fighter_(pair.fighter) {}
    [[nodiscard]] Result<std::monostate> preload(const net::pilot::Snapshot &ack,
                                                 const flight::Snapshot &carrier,
                                                 const std::optional<flight::Snapshot> &fighter);
    [[nodiscard]] std::optional<flight::CameraFrame> preview(std::uint64_t vessel) const;
    [[nodiscard]] net::pilot::Lease confirmed() const { return lease_; }

  private:
    std::uint64_t carrier_, fighter_;
    net::pilot::Lease lease_{};
    Tick tick_{};
    std::optional<flight::CameraFrame> home_, remote_;
};
} // namespace ngen::client
