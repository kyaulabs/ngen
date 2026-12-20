#include "maintenance.hpp"
#include <net/pilot_session.hpp>
#include <net/replication/channel.hpp>
#include <string_view>
#include <sys/stat.h>

using namespace ngen;
namespace pilot = net::pilot;
namespace rep = net::replication;
namespace dev = net::dev;
namespace loop = ngen::test::loopback;
using namespace std::chrono_literals;
using loop::barrier;
using loop::check;
using loop::detach_barrier;
using loop::Endpoint;
using loop::receive;
using loop::receive_credentials;
using loop::sign_request;
using loop::value;

namespace {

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

void host_process(int directory, Endpoint endpoint, bool restart) {
    const auto [fd, port] = endpoint;
    const auto credentials = receive_credentials(fd);
    constexpr std::array<std::uint64_t, 1> approved{7};
    Events events;
    constexpr net::PilotSeat seat{7, 42, 2};
    const auto expected = restart ? loop::receive_value<Tick>(fd) : Tick{};
    events.authority =
        restart ? value(net::PilotAuthority::restore(seat, expected,
                                                     loop::load<pilot::Checkpoint>(directory)),
                        "authority restore failed")
                : value(net::PilotAuthority::open(seat), "authority creation failed");
    auto listener = value(net::Listener::open(credentials, port, approved, 1, &events),
                          "listener creation failed");
    Tick completed{};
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
            if (!tick.receipt || !tick.snapshot)
                throw std::runtime_error("native reply missing");
            completed = tick.snapshot->tick;
            send(pilot::encode(*tick.receipt));
            send(value(pilot::encode(*tick.snapshot), "native snapshot encoding failed"));
            const auto frame =
                value(interest.publish(completed, world), "replication publish failed");
            send(frame.bytes());
            events.staged = false;
        }
        if (loop::control_ready(fd)) {
            const auto command = loop::receive_value<char>(fd);
            if (command == 'm') {
                const auto checkpoint = value(events.authority->stop(), "authority stop failed");
                listener.reset();
                check(loop::send_value(fd, completed) && loop::receive_value<char>(fd) == 'w',
                      "maintenance cut not confirmed");
                loop::save(directory, checkpoint);
                return;
            }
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

void client_process(Endpoint endpoint) {
    const auto [fd, port] = endpoint;
    const auto credentials = receive_credentials(fd);
    const auto connect = [&]() { return loop::connect_client(credentials, port); };
    auto client = connect();
    const auto initial = receive<pilot::Snapshot>(*client, pilot::decode_snapshot);
    check(initial.lease.vessel == 42, "wrong vessel for authenticated client");
    auto prediction = value(net::PilotPrediction::open(initial), "prediction creation failed");
    const auto input =
        value(prediction->predict({{1, 0, 0}, {.25F, -.5F, 1}, false}), "prediction failed");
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
    check(loop::receive_value<char>(fd, 12s) == 'c', "client did not receive restart notice");
    client = connect();
    const auto restored = receive<pilot::Snapshot>(*client, pilot::decode_snapshot);
    check(restored.tick == snapshot.tick && restored.position_metres == snapshot.position_metres &&
              restored.rotation_xyzw == snapshot.rotation_xyzw &&
              restored.velocity_mps == snapshot.velocity_mps &&
              restored.angular_velocity_rps == snapshot.angular_velocity_rps,
          "server restart lost completed flight");
    check(restored.lease.vessel == 42 && restored.lease.authority != initial.lease.authority &&
              restored.applied_sequence == 0,
          "restart did not replace control");
    prediction = value(net::PilotPrediction::open(restored), "prediction restart failed");
    const auto fresh = value(prediction->predict({}), "coast prediction failed");
    auto stale = fresh;
    stale.lease = initial.lease;
    check(
        std::holds_alternative<std::monostate>(client->send(value(pilot::encode(stale), "encode"))),
        "previous authority replay send failed");
    check(receive<pilot::Receipt>(*client, pilot::decode_receipt) ==
              pilot::Receipt{restored.tick, fresh.sequence, pilot::Verdict::denied},
          "previous server's lease survived restart");
    check(
        std::holds_alternative<std::monostate>(client->send(value(pilot::encode(fresh), "encode"))),
        "fresh input send failed");
    check(receive<pilot::Receipt>(*client, pilot::decode_receipt) ==
              pilot::Receipt{Tick{snapshot.tick.value + 1}, 1, pilot::Verdict::applied},
          "fresh lease did not advance exactly one tick");
    const auto coast = receive<pilot::Snapshot>(*client, pilot::decode_snapshot);
    // Prediction advances motion, never the server's applied sequence.
    auto expected = prediction->predicted();
    check(expected.applied_sequence == 0, "prediction acknowledged its own input");
    expected.applied_sequence = fresh.sequence;
    check(coast == expected && coast.position_metres[0] > restored.position_metres[0],
          "prediction diverged after restart");
    const auto confirmed = value(prediction->reconcile(coast), "restart correction failed");
    check(confirmed.retired == 1 && confirmed.metres == 0.0 && prediction->predicted() == coast,
          "restarted input was not confirmed");
    check(loop::send_value(fd, 'p'), "client did not report restart verification");
    check(loop::receive_value<char>(fd) == 'q', "client did not receive its stop command");
}

void authorized_loopback(bool maintenance) {
    constexpr dev::Subject server{net::EndpointRole::server, 4};
    constexpr dev::Subject pilot_subject{net::EndpointRole::client, 7};
    constexpr std::array approved{server, pilot_subject};
    const auto port = loop::free_port();
    // The launcher predates the issuer. Neither server inherits its private
    // root or the client's channel. Reap the old process before starting a new one.
    loop::Child host([&](int fd) {
        if (maintenance)
            detach_barrier();
        loop::restart_servers({fd, port}, host_process);
    });
    loop::Child client([&](int fd) {
        close(host.channel); // The client must not inherit the server's issuer channel.
        if (maintenance) {
            detach_barrier();
            struct stat input = {};
            struct stat output = {};
            check(fstat(STDIN_FILENO, &input) == 0 && fstat(STDOUT_FILENO, &output) == 0 &&
                      !S_ISFIFO(input.st_mode) && !S_ISFIFO(output.st_mode),
                  "client inherited maintenance control pipes");
        }
        client_process({fd, port});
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
    check(loop::send_value(host.channel, 'm'), "maintenance request failed");
    const auto cut = loop::receive_value<Tick>(host.channel);
    check(cut == Tick{2}, "server did not stop at the expected tick");
    if (maintenance)
        barrier("stopped 2");
    check(loop::send_value(host.channel, 'w') && loop::receive_value<char>(host.channel) == 'x',
          "server did not save and exit");
    if (maintenance)
        barrier("exited");
    check(loop::send_value(host.channel, root) && loop::send_value(host.channel, cut),
          "could not provision restarted server");
    sign_request(*issuer, host.channel, server, 120s);
    check(loop::receive_value<char>(host.channel) == 'r', "server did not reopen");
    check(loop::send_value(client.channel, 'c'), "could not request post-restart connection");
    sign_request(*issuer, client.channel, pilot_subject, 120s);
    check(loop::receive_value<char>(client.channel) == 'p', "restart verification failed");
    client.finish();
    host.finish();
}
} // namespace

int main(int argc, char **argv) try {
    check(argc == 1 || (argc == 2 && std::string_view{argv[1]} == "--maintenance"),
          "unknown SDK test option");
    authorized_loopback(argc == 2);
    return 0;
} catch (const std::exception &error) {
    std::fprintf(stderr, "Multiplayer SDK: %s\n", error.what());
    return 1;
}
