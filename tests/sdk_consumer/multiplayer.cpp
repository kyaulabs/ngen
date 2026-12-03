#include "local_process.hpp"
#include <algorithm>
#include <net/dev/issuer.hpp>
#include <net/pilot_session.hpp>
#include <net/replication/channel.hpp>
#include <utility>

using namespace ngen;
namespace pilot = net::pilot;
namespace rep = net::replication;
namespace dev = net::dev;
namespace loop = ngen::test::loopback;
using namespace std::chrono_literals;
using loop::check;

namespace {
template <class T> T value(Result<T> result, const char *message) {
    if (auto *ok = std::get_if<T>(&result))
        return std::move(*ok);
    throw std::runtime_error(message);
}

template <std::size_t Capacity> struct PublicBytes {
    std::array<unsigned char, Capacity> bytes{};
    std::size_t size{};
};
using Request = PublicBytes<dev::Issuer::request_capacity>;
using Leaf = PublicBytes<dev::Issuer::leaf_capacity>;

net::Credentials receive_credentials(int fd) {
    const auto root = loop::receive_value<std::array<unsigned char, 32>>(fd);
    return {root, [fd](std::span<const unsigned char> request, std::span<unsigned char> output) {
                Request packet;
                check(request.size() <= packet.bytes.size(), "public request exceeds IPC budget");
                packet.size = request.size();
                std::ranges::copy(request, packet.bytes.begin());
                check(loop::send_value(fd, packet), "could not submit public request");
                const auto leaf = loop::receive_value<Leaf>(fd);
                check(leaf.size && leaf.size <= leaf.bytes.size() && leaf.size <= output.size(),
                      "launcher did not issue a bounded leaf");
                std::ranges::copy(std::span{leaf.bytes}.first(leaf.size), output.begin());
                return leaf.size;
            }};
}

void sign_request(const dev::Issuer &issuer, int fd, dev::Subject subject,
                  std::chrono::seconds lifetime) {
    const auto request = loop::receive_value<Request>(fd);
    check(request.size <= request.bytes.size(), "launcher received an oversized request");
    Leaf reply;
    reply.size = value(
        issuer.issue(subject, std::span{request.bytes}.first(request.size), reply.bytes, lifetime),
        "issuer rejected authorized request");
    check(loop::send_value(fd, reply), "could not return the signed leaf");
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

void host_process(int fd, std::uint16_t port) {
    const auto credentials = receive_credentials(fd);
    constexpr std::array<std::uint64_t, 1> approved{7};
    Events events;
    events.authority = value(net::PilotAuthority::open({7, 42, 2}), "authority creation failed");
    auto listener = value(net::Listener::open(credentials, port, approved, 1, &events),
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
            if (command == 'n') {
                value(listener->renew(credentials.issue_leaf), "listener renewal failed");
                check(loop::send_value(fd, 'r'), "renewal acknowledgement failed");
            } else {
                check(command == 's' && loop::send_value(fd, status.active),
                      "listener status failed");
            }
        }
        std::this_thread::sleep_for(2ms);
    }
}

void client_process(int fd, std::uint16_t port) {
    const auto credentials = receive_credentials(fd);
    const auto connect = [&]() {
        auto client = value(net::Client::connect(credentials, port, 4), "client creation failed");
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
    check(loop::send_value(fd, 'a'), "client did not report initial exchange");
    check(loop::receive_value<char>(fd) == 'w', "client did not receive renewal notice");
    check(client->poll() == net::ClientStatus::admitted, "renewal closed the peer prematurely");
    const auto expiry = std::chrono::steady_clock::now() + 9s;
    while (client->poll() == net::ClientStatus::admitted &&
           std::chrono::steady_clock::now() < expiry)
        std::this_thread::sleep_for(10ms);
    check(client->poll() == net::ClientStatus::closed, "renewal extended the old session");
    client.reset();
    check(loop::send_value(fd, 'e'), "client did not report old leaf expiry");
    check(loop::receive_value<char>(fd) == 'c', "client did not receive reconnect command");
    client = connect();
    const auto reopened = receive<pilot::Snapshot>(*client, pilot::decode_snapshot);
    check(reopened.lease.version > initial.lease.version && reopened.tick == snapshot.tick,
          "reconnect reused a lease or reset the flight tick");
    check(std::holds_alternative<std::monostate>(client->send(wire)), "stale replay send failed");
    check(receive<pilot::Receipt>(*client, pilot::decode_receipt) ==
              pilot::Receipt{reopened.tick, input.sequence, pilot::Verdict::denied},
          "old lease controlled a new admission");
    client.reset();
    check(loop::send_value(fd, 'p'), "client did not report reconnect verification");
    check(loop::receive_value<char>(fd) == 'q', "client did not receive its stop command");
}

void authorized_loopback() {
    constexpr dev::Subject server{net::EndpointRole::server, 4};
    constexpr dev::Subject pilot_subject{net::EndpointRole::client, 7};
    constexpr std::array approved{server, pilot_subject};
    const auto port = loop::free_port();
    loop::Child host([&](int fd) { host_process(fd, port); });
    loop::Child client([&](int fd) {
        close(host.channel); // The client must not inherit the server's issuer channel.
        client_process(fd, port);
    });
    // Both endpoints already exist. Only the parent ever owns the private root.
    const auto issuer = value(dev::Issuer::create(approved), "development issuer creation failed");
    const auto root = issuer->root_public_key();
    check(loop::send_value(host.channel, root), "could not send the public root to the listener");
    sign_request(*issuer, host.channel, server, 6s);
    check(loop::receive_value<char>(host.channel) == 'r', "listener did not start");
    check(loop::send_value(client.channel, root), "could not send the public root to the client");
    sign_request(*issuer, client.channel, pilot_subject, dev::Issuer::maximum_lifetime);
    check(loop::receive_value<char>(client.channel) == 'a',
          "initial authenticated exchange failed");
    check(loop::send_value(host.channel, 'n'), "could not request renewal");
    sign_request(*issuer, host.channel, server, 120s);
    check(loop::receive_value<char>(host.channel) == 'r', "listener did not renew");
    check(loop::send_value(client.channel, 'w') &&
              loop::receive_value<char>(client.channel, 10s) == 'e',
          "the original peer did not expire after listener renewal");
    const auto end = std::chrono::steady_clock::now() + 2s;
    for (;;) {
        check(loop::send_value(host.channel, 's'), "could not query departure");
        if (!loop::receive_value<std::size_t>(host.channel))
            break;
        check(std::chrono::steady_clock::now() < end, "old admission did not retire");
        std::this_thread::sleep_for(2ms);
    }
    check(loop::send_value(client.channel, 'c'), "could not request a fresh connection");
    sign_request(*issuer, client.channel, pilot_subject, 120s);
    check(loop::receive_value<char>(client.channel) == 'p', "renewed authentication failed");
    client.finish();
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
