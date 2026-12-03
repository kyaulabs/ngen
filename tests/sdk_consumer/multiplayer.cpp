#include "loopback_fixture.hpp"
#include <net/pilot_session.hpp>
#include <net/replication/channel.hpp>
#include <utility>

using namespace ngen;
namespace pilot = net::pilot;
namespace rep = net::replication;
namespace loop = ngen::test::loopback;
using namespace std::chrono_literals;
using loop::check;

namespace {
template <class T> T value(Result<T> result, const char *message) {
    if (auto *ok = std::get_if<T>(&result))
        return std::move(*ok);
    throw std::runtime_error(message);
}

template <class T, class Decode> T receive(net::Client &client, Decode decode) {
    std::array<unsigned char, net::payload_capacity> bytes{};
    const auto end = std::chrono::steady_clock::now() + 3s;
    while (std::chrono::steady_clock::now() < end) {
        const auto count = value(client.receive(bytes), "client receive failed");
        if (count)
            return value<T>(decode(std::span{bytes}.first(count)), "reply decode failed");
        std::this_thread::sleep_for(2ms);
    }
    throw std::runtime_error("authoritative reply timed out");
}

struct Events final : net::ListenerEvents {
    std::unique_ptr<net::PilotAuthority> authority;
    net::Peer peer{};
    std::optional<pilot::Snapshot> joined_state;
    std::optional<pilot::Receipt> refusal;
    bool staged{}, failed{};

    void joined(net::Peer admitted) noexcept override {
        const auto granted = authority->grant(admitted);
        if (const auto *snapshot = std::get_if<pilot::Snapshot>(&granted)) {
            joined_state = *snapshot;
            peer = admitted;
        } else {
            failed = true;
        }
    }
    void left(net::Peer disconnected) noexcept override {
        authority->revoke(disconnected);
        if (peer == disconnected) {
            peer = {};
            staged = false;
        }
    }
    void received(net::Peer sender, std::span<const unsigned char> bytes) noexcept override {
        refusal = authority->submit(sender, bytes);
        staged |= !refusal;
    }
};

void host_process(int fd, const loop::Fixture &issuer, std::uint16_t port) {
    constexpr std::array<std::uint64_t, 1> approved{7};
    Events events;
    events.authority = value(net::PilotAuthority::open({7, 42, 2}), "authority creation failed");
    auto listener =
        value(net::Listener::open(issuer.credential(true, 4), port, approved, 1, &events),
              "listener creation failed");
    rep::Sender interest({42, 1000, 68});
    constexpr std::array world{rep::Candidate{42, {}}, rep::Candidate{3, {1001, 0, 0}, true},
                               rep::Candidate{9, {100, 0, 0}}};
    check(loop::send_value(fd, 'r'), "listen readiness failed");
    const auto send = [&](std::span<const unsigned char> bytes) {
        check(std::holds_alternative<std::monostate>(listener->send(events.peer, bytes)),
              "listener send failed");
    };
    for (;;) {
        const auto status = listener->poll();
        check(!events.failed, "seat grant failed");
        if (events.joined_state) {
            send(value(pilot::encode(*events.joined_state), "join snapshot encoding failed"));
            events.joined_state.reset();
        }
        if (events.refusal) {
            send(pilot::encode(*events.refusal));
            events.refusal.reset();
        }
        if (events.staged) {
            const auto tick = value(events.authority->step(), "native step failed");
            check(tick.receipt.has_value() && tick.snapshot.has_value(), "native reply missing");
            send(pilot::encode(tick.receipt.value()));
            send(value(pilot::encode(tick.snapshot.value()), "native snapshot encoding failed"));
            const auto frame = value(interest.publish(tick.snapshot.value().tick, world),
                                     "replication publish failed");
            send(frame.bytes());
            events.staged = false;
        }
        if (loop::control_ready(fd)) {
            const auto command = loop::receive_value<char>(fd);
            if (command == 'q')
                return;
            check(command == 's' && loop::send_value(fd, status.active), "listener status failed");
        }
        std::this_thread::sleep_for(2ms);
    }
}

void authorized_loopback() {
    const loop::Fixture issuer;
    const auto port = loop::free_port();
    loop::Child host([&](int fd) { host_process(fd, issuer, port); });
    check(loop::receive_value<char>(host.channel) == 'r', "listener did not start");
    const auto connect = [&]() {
        auto client = value(net::Client::connect(issuer.credential(false, 7), port, 4),
                            "client creation failed");
        const auto end = std::chrono::steady_clock::now() + 3s;
        while (std::chrono::steady_clock::now() < end) {
            const auto status = client->poll();
            if (status == net::ClientStatus::admitted)
                return client;
            check(status == net::ClientStatus::pending, "client was refused");
            std::this_thread::sleep_for(2ms);
        }
        throw std::runtime_error("client admission timed out");
    };
    auto client = connect();
    const auto initial = receive<pilot::Snapshot>(*client, pilot::decode_snapshot);
    check(initial.lease.vessel == 42, "wrong vessel for authenticated client");
    auto prediction = value(net::PilotPrediction::open(initial), "prediction creation failed");
    const auto input = value(prediction->predict({{1, 0, 0}, {}, false}), "prediction failed");
    const auto wire = value(pilot::encode(input), "input encoding failed");
    check(std::holds_alternative<std::monostate>(client->send(wire)), "input send failed");
    check(receive<pilot::Receipt>(*client, pilot::decode_receipt) ==
              pilot::Receipt{input.tick, input.sequence, pilot::Verdict::applied},
          "native receipt missing");
    const auto snapshot = receive<pilot::Snapshot>(*client, pilot::decode_snapshot);
    check(prediction->predicted().position_metres == snapshot.position_metres &&
              snapshot.position_metres[0] > 0,
          "prediction and authority disagree on native motion");
    const auto correction = value(prediction->reconcile(snapshot), "reconciliation failed");
    check(correction.metres == 0.0 && prediction->predicted() == snapshot,
          "snapshot not installed");

    rep::Receiver receiver(42);
    const auto feedback =
        receive<rep::Feedback>(*client, [&](auto bytes) { return receiver.apply(bytes); });
    const auto view = receiver.view();
    check(feedback.response == rep::Response::applied && view.count == 2 && view.items[0].id == 3 &&
              view.items[1].id == 42,
          "critical state did not fit its budget");
    client.reset();
    const auto end = std::chrono::steady_clock::now() + 2s;
    for (;;) {
        check(loop::send_value(host.channel, 's'), "could not query departure");
        if (!loop::receive_value<std::size_t>(host.channel))
            break;
        check(std::chrono::steady_clock::now() < end, "old admission did not retire");
        std::this_thread::sleep_for(2ms);
    }
    client = connect();
    const auto reopened = receive<pilot::Snapshot>(*client, pilot::decode_snapshot);
    check(reopened.lease.version > initial.lease.version && reopened.tick == snapshot.tick,
          "reconnect reused a lease or reset the flight tick");
    check(std::holds_alternative<std::monostate>(client->send(wire)), "stale replay send failed");
    check(receive<pilot::Receipt>(*client, pilot::decode_receipt) ==
              pilot::Receipt{reopened.tick, input.sequence, pilot::Verdict::denied},
          "old lease controlled a new admission");
    client.reset();
    host.finish();
}
} // namespace

int main() try {
    authorized_loopback();
    return 0;
} catch (const std::exception &error) {
    std::fprintf(stderr, "Multiplayer SDK: %s\n", error.what());
    return 1;
}
