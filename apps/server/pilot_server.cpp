#include "pilot_server.hpp"
#include <new>
#include <openssl/rand.h>
#include <utility>

namespace ngen::server {
static_assert(pilot::InputWire{}.size() <= net::payload_capacity);
static_assert(pilot::SnapshotWire{}.size() <= net::payload_capacity);
static_assert(pilot::ReceiptWire{}.size() <= net::payload_capacity);

PilotServer::PilotServer(std::unique_ptr<PilotAuthority> authority)
    : authority_(std::move(authority)) {}

Result<std::unique_ptr<PilotServer>> PilotServer::open(const net::Credentials &credentials,
                                                       std::uint16_t port, Seat seat) try {
    AuthorityInstance instance;
    if (RAND_bytes(reinterpret_cast<unsigned char *>(&instance.value), sizeof(instance.value)) !=
            1 ||
        instance.value == 0)
        return Error::closed;
    auto authority = PilotAuthority::create(seat, instance);
    if (const auto *error = std::get_if<Error>(&authority))
        return *error;
    auto server = std::unique_ptr<PilotServer>(
        new PilotServer(std::get<std::unique_ptr<PilotAuthority>>(std::move(authority))));
    const std::array approved{seat.identity};
    auto listener = net::Listener::open(credentials, port, approved, 1, server.get());
    if (const auto *error = std::get_if<Error>(&listener))
        return *error;
    server->listener_ = std::get<std::unique_ptr<net::Listener>>(std::move(listener));
    return server;
} catch (const std::bad_alloc &) {
    return Error::capacity;
}

net::ListenerStatus PilotServer::poll() { return listener_->poll(); }

void PilotServer::joined(net::Peer peer) noexcept {
    const auto lease = authority_->grant(peer);
    if (const auto *snapshot = std::get_if<pilot::Snapshot>(&lease)) {
        controller_ = peer;
        publish(peer, *snapshot);
    } else {
        listener_->disconnect(peer);
    }
}

void PilotServer::left(net::Peer peer) noexcept {
    authority_->revoke(peer);
    if (controller_ == peer)
        controller_ = {};
}

void PilotServer::received(net::Peer peer, std::span<const unsigned char> bytes) noexcept {
    if (const auto receipt = authority_->submit(peer, bytes))
        send(peer, *receipt);
}

void PilotServer::send(net::Peer peer, const pilot::Receipt &receipt) noexcept {
    if (std::holds_alternative<Error>(listener_->send(peer, pilot::encode(receipt))))
        listener_->disconnect(peer);
}

void PilotServer::publish(net::Peer peer, const pilot::Snapshot &snapshot) noexcept {
    const auto encoded = pilot::encode(snapshot);
    const auto *frame = std::get_if<pilot::SnapshotWire>(&encoded);
    if (!frame || std::holds_alternative<Error>(listener_->send(peer, *frame)))
        listener_->disconnect(peer);
}

Result<std::monostate> PilotServer::step() {
    // Process disconnection and expiry before any staged input crosses its tick.
    static_cast<void>(poll());
    const auto advanced = authority_->step();
    if (const auto *error = std::get_if<Error>(&advanced)) {
        listener_->disconnect(controller_);
        return *error;
    }
    const auto &tick = std::get<PilotTick>(advanced);
    if (tick.receipt && controller_.admission)
        send(controller_, *tick.receipt);
    if (tick.snapshot && controller_.admission)
        publish(controller_, *tick.snapshot);
    return std::monostate{};
}
} // namespace ngen::server
