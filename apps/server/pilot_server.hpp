#pragma once
#include "pilot_authority.hpp"

namespace ngen::server {
// Reference composition: one authenticated pilot seat, one native domain.
// The owner pumps transport and advances explicit native ticks independently.
class PilotServer final : private net::ListenerEvents {
  public:
    [[nodiscard]] static Result<std::unique_ptr<PilotServer>>
    open(const net::Credentials &credentials, std::uint16_t port, Seat seat);
    [[nodiscard]] net::ListenerStatus poll();
    [[nodiscard]] Result<std::monostate> step();

  private:
    explicit PilotServer(std::unique_ptr<PilotAuthority> authority);
    void joined(net::Peer peer) noexcept override;
    void left(net::Peer peer) noexcept override;
    void received(net::Peer peer, std::span<const unsigned char> bytes) noexcept override;
    void publish(net::Peer peer, const pilot::Snapshot &snapshot) noexcept;
    void send(net::Peer peer, const pilot::Receipt &receipt) noexcept;
    std::unique_ptr<PilotAuthority> authority_;
    net::Peer controller_{};
    // Events refer to this object; destroy the listener first.
    std::unique_ptr<net::Listener> listener_;
};
} // namespace ngen::server
