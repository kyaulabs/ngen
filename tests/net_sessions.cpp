#include "net/replication/channel.hpp"
#include "net/transport/session.hpp"
#include "sdk_consumer/loopback_fixture.hpp"
#if defined(NGEN_NET_PILOT_TEST)
#include "client/prediction/pilot.hpp"
#include "security/encounter.hpp"
#include "server/pilot_server.hpp"
void encounter_restart(bool maintenance);
void encounter_recovery(bool database);
#endif
#include <algorithm>
#include <array>
#include <charconv>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <memory>
#include <openssl/rand.h>
#include <optional>
#include <stdexcept>
#include <steam/isteamnetworkingutils.h>
#include <steam/steamnetworkingsockets.h>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

namespace {
using namespace std::chrono_literals;
using ngen::net::Client;
using ngen::net::ClientStatus;
using ngen::net::Credentials;
using ngen::net::Listener;
using ngen::net::ListenerStatus;
using ngen::test::loopback::check;
using ngen::test::loopback::Child;
using ngen::test::loopback::control_ready;
using ngen::test::loopback::Fixture;
using ngen::test::loopback::free_port;
using ngen::test::loopback::receive_value;
using ngen::test::loopback::send_value;

ListenerStatus inspect(Child &server) {
    check(send_value(server.channel, 's'), "failed to ask listener for status");
    return receive_value<ListenerStatus>(server.channel);
}

Child client(const Credentials &credentials, std::uint16_t port, std::uint64_t expected,
             bool reject_at_startup = false) {
    return Child([&](int fd) {
        auto opened = Client::connect(credentials, port, expected);
        auto *handle = std::get_if<std::unique_ptr<Client>>(&opened);
        check((handle == nullptr) == reject_at_startup, "unexpected client startup outcome");
        auto status = handle ? ClientStatus::pending : ClientStatus::closed;
        const auto end = std::chrono::steady_clock::now() + 4s;
        while (status == ClientStatus::pending && std::chrono::steady_clock::now() < end) {
            status = (*handle)->poll();
            std::this_thread::sleep_for(2ms);
        }
        check(send_value(fd, status), "failed to report client state");
        for (;;) {
            if (handle)
                status = (*handle)->poll();
            if (control_ready(fd)) {
                const auto command = receive_value<char>(fd);
                if (command == 'q')
                    break;
                check(command == 's' && send_value(fd, status), "client status exchange failed");
            }
            std::this_thread::sleep_for(2ms);
        }
    });
}

// A normal authenticated peer resubmits its old admission response on a fresh
// connection. This checks the server's public receive boundary, not GNS packets.
void stale_response(const Credentials &credential, std::uint16_t port) {
    SteamNetworkingErrMsg error{};
    check(GameNetworkingSockets_Init(nullptr, error), "fixture peer init failed");
    struct Cleanup {
        ~Cleanup() { GameNetworkingSockets_Kill(); }
    } cleanup;
    auto &api = *SteamNetworkingSockets();
    auto &utils = *SteamNetworkingUtils();
    check(utils.SetGlobalConfigValueInt32(k_ESteamNetworkingConfig_IP_AllowWithoutAuth, 0) &&
              utils.SetGlobalConfigValueInt32(k_ESteamNetworkingConfig_IPLocalHost_AllowWithoutAuth,
                                              0) &&
              utils.SetGlobalConfigValueInt32(k_ESteamNetworkingConfig_Unencrypted, 0) &&
              GameNetworkingSockets_NgenSetTrustRoot(credential.root_public_key.data(),
                                                     ngen::net::application_id),
          "fixture peer trust configuration failed");
    std::array<unsigned char, 512> request{}, leaf{};
    int size = static_cast<int>(request.size());
    check(api.GetCertificateRequest(&size, request.data(), error) && size > 0 &&
              !std::cmp_greater(size, request.size()),
          "fixture peer request failed");
    const auto signed_size =
        credential.issue_leaf(std::span{request}.first(static_cast<std::size_t>(size)), leaf);
    check(api.SetCertificate(leaf.data(), static_cast<int>(signed_size), error),
          "fixture peer certificate failed");

    SteamNetworkingIPAddr address{};
    address.SetIPv4(INADDR_LOOPBACK, port);
    const auto open = [&]() {
        const auto conn = api.ConnectByIPAddress(address, 0, nullptr);
        check(conn != k_HSteamNetConnection_Invalid, "fixture peer connection failed");
        return conn;
    };
    const auto read = [&](HSteamNetConnection connection, std::span<unsigned char> bytes_in) {
        const auto end = std::chrono::steady_clock::now() + 3s;
        while (std::chrono::steady_clock::now() < end) {
            SteamNetworkingMessage_t *raw{};
            const auto received = api.ReceiveMessagesOnConnection(connection, &raw, 1);
            if (received == 1) {
                const bool exact = std::cmp_equal(raw->m_cbSize, bytes_in.size());
                if (exact)
                    std::memcpy(bytes_in.data(), raw->m_pData, bytes_in.size());
                raw->Release();
                check(exact, "fixture peer received wrong size");
                return;
            }
            check(received == 0, "fixture peer closed before message");
            std::this_thread::sleep_for(2ms);
        }
        throw std::runtime_error("fixture peer timed out");
    };
    const auto send = [&](HSteamNetConnection conn, const std::array<unsigned char, 17> &echo) {
        check(api.SendMessageToConnection(
                  conn, echo.data(), static_cast<std::uint32_t>(echo.size()),
                  k_nSteamNetworkingSend_ReliableNoNagle, nullptr) == k_EResultOK,
              "fixture peer send failed");
    };
    const auto first = open();
    std::array<unsigned char, 17> old{};
    read(first, old);
    check(old[0] == 1, "missing first challenge");
    old[0] = 2;
    send(first, old);
    std::array<unsigned char, 1> ack{};
    read(first, ack);
    check(ack[0] == 3, "current response did not admit the fixture peer");
    check(api.CloseConnection(first, 1000, nullptr, false), "fixture peer could not disconnect");
    std::this_thread::sleep_for(100ms);
    const auto second = open();
    std::array<unsigned char, 17> fresh{};
    read(second, fresh);
    check(fresh[0] == 1 &&
              !std::ranges::equal(std::span{fresh}.subspan(1), std::span{old}.subspan(1)),
          "reconnect reused the previous challenge");
    send(second, old);
    const auto end = std::chrono::steady_clock::now() + 3s;
    while (std::chrono::steady_clock::now() < end) {
        SteamNetConnectionInfo_t info{};
        if (!api.GetConnectionInfo(second, &info) ||
            info.m_eState == k_ESteamNetworkingConnectionState_ClosedByPeer)
            return;
        std::this_thread::sleep_for(2ms);
    }
    throw std::runtime_error("prior admission response was not rejected");
}

void run() {
    const Fixture fixture;
    const auto port = free_port();
    Child server([&](int fd) {
        constexpr std::array<std::uint64_t, 2> approved{5, 6};
        auto failing = fixture.credential(true, 4);
        failing.issue_leaf = [](auto, auto) -> std::size_t {
            throw std::runtime_error("fixture issuer unavailable");
        };
        const auto denied = Listener::open(failing, port, approved, 1);
        const auto *reason = std::get_if<ngen::Error>(&denied);
        check(reason && *reason == ngen::Error::closed, "issuer failure did not close startup");
        auto opened = Listener::open(fixture.credential(true, 4), port, approved, 1);
        auto *handle = std::get_if<std::unique_ptr<Listener>>(&opened);
        check(handle != nullptr, "listener refused explicit project certificate");
        check(send_value(fd, 'r'), "failed to report listener readiness");
        for (;;) {
            const auto state = (*handle)->poll();
            if (control_ready(fd)) {
                const auto command = receive_value<char>(fd);
                if (command == 'q')
                    break;
                check(command == 's' && send_value(fd, state), "listener status exchange failed");
            }
            std::this_thread::sleep_for(2ms);
        }
    });
    check(receive_value<char>(server.channel) == 'r', "listener readiness mismatch");
    {
        auto first = client(fixture.credential(false, 5), port, 4);
        check(receive_value<ClientStatus>(first.channel) == ClientStatus::admitted,
              "valid client was not admitted by the expected server");
        const auto granted = inspect(server);
        check(granted.active == 1 && granted.admitted == 1,
              "listener did not record one admission");
        auto extra = client(fixture.credential(false, 6), port, 4);
        check(receive_value<ClientStatus>(extra.channel) == ClientStatus::closed,
              "excess client was admitted");
        check(inspect(server).full == 1, "listener did not record bounded rejection");
        extra.finish();
        first.finish();
    }
    const auto deadline = std::chrono::steady_clock::now() + 2s;
    while (inspect(server).active && std::chrono::steady_clock::now() < deadline)
        std::this_thread::sleep_for(5ms);
    check(inspect(server).active == 0, "disconnect failed to return the seat");
    {
        auto wrong_server = client(fixture.credential(false, 5), port, 9);
        check(receive_value<ClientStatus>(wrong_server.channel) == ClientStatus::closed,
              "wrong server identity was accepted");
        wrong_server.finish();
        auto expired = client(fixture.credential(false, 5, -1), port, 4, true);
        check(receive_value<ClientStatus>(expired.channel) == ClientStatus::closed,
              "expired credential was accepted");
        expired.finish();
        auto unapproved = client(fixture.credential(false, 7), port, 4);
        check(receive_value<ClientStatus>(unapproved.channel) == ClientStatus::closed,
              "client outside the allowlist was admitted");
        unapproved.finish();
        const Fixture foreign;
        auto outsider = client(foreign.credential(false, 5), port, 4);
        check(receive_value<ClientStatus>(outsider.channel) == ClientStatus::closed,
              "approved ID under another root was admitted");
        outsider.finish();
        check(inspect(server).admitted == 1, "a denied client changed admitted count");
    }
    const auto before_replay = inspect(server);
    {
        Child replay([&](int fd) {
            stale_response(fixture.credential(false, 5), port);
            check(send_value(fd, 'r'), "failed to report replay result");
            while (!control_ready(fd))
                std::this_thread::sleep_for(2ms);
        });
        check(receive_value<char>(replay.channel) == 'r', "replay fixture failed");
        replay.finish();
    }
    const auto after_replay = inspect(server);
    check(after_replay.admitted == before_replay.admitted + 1 &&
              after_replay.refused == before_replay.refused + 1 && after_replay.active == 0,
          "a stale response changed admission state");
    auto reconnect = client(fixture.credential(false, 5, 5), port, 4);
    check(receive_value<ClientStatus>(reconnect.channel) == ClientStatus::admitted,
          "approved client could not reconnect");
    check(inspect(server).admitted == 3, "reconnect did not create a new admission");
    const auto expiry_deadline = std::chrono::steady_clock::now() + 8s;
    while (inspect(server).active && std::chrono::steady_clock::now() < expiry_deadline)
        std::this_thread::sleep_for(10ms);
    const auto retired = inspect(server);
    check(retired.active == 0 && retired.expired > 0, "expired live session retained its seat");
    reconnect.finish();

    auto online = client(fixture.credential(false, 6), port, 4);
    check(receive_value<ClientStatus>(online.channel) == ClientStatus::admitted,
          "expiry did not free the seat for the next peer");
    server.finish();
    const auto close_deadline = std::chrono::steady_clock::now() + 2s;
    bool closed = false;
    while (std::chrono::steady_clock::now() < close_deadline) {
        check(send_value(online.channel, 's'), "client shutdown status request failed");
        if (receive_value<ClientStatus>(online.channel) == ClientStatus::closed) {
            closed = true;
            break;
        }
        std::this_thread::sleep_for(5ms);
    }
    check(closed, "listener shutdown did not notify active client");
    online.finish();
}

std::unique_ptr<Client> connect_admitted(const Credentials &credentials, std::uint16_t port) {
    auto client = std::get<std::unique_ptr<Client>>(Client::connect(credentials, port, 4));
    const auto end = std::chrono::steady_clock::now() + 3s;
    while (std::chrono::steady_clock::now() < end) {
        const auto status = client->poll();
        if (status == ClientStatus::admitted)
            return client;
        check(status == ClientStatus::pending, "fixture client admission was rejected");
        std::this_thread::sleep_for(2ms);
    }
    throw std::runtime_error("fixture client admission timed out");
}

template <class T, class Decode> T receive_payload(Client &client, Decode decode) {
    std::array<unsigned char, ngen::net::payload_capacity> buffer{};
    const auto end = std::chrono::steady_clock::now() + 3s;
    while (std::chrono::steady_clock::now() < end) {
        const auto count = std::get<std::size_t>(client.receive(buffer));
        if (count)
            return std::get<T>(decode(std::span{buffer}.first(count)));
        std::this_thread::sleep_for(2ms);
    }
    throw std::runtime_error("authoritative reply timed out");
}

void renew_listener_leaf() {
    const Fixture fixture, foreign;
    const auto port = free_port();
    Child server([&](int fd) {
        constexpr std::array<std::uint64_t, 1> approved{5};
        auto listener = std::get<std::unique_ptr<Listener>>(
            Listener::open(fixture.credential(true, 4, 5), port, approved, 1));
        check(send_value(fd, 'r'), "renewal listener readiness failed");
        for (;;) {
            const auto state = listener->poll();
            if (control_ready(fd)) {
                const auto command = receive_value<char>(fd);
                if (command == 'q')
                    break;
                if (command == 's') {
                    check(send_value(fd, state), "renewal listener status failed");
                } else if (command == 'n') {
                    const auto renewal = listener->renew(fixture.credential(true, 4).issue_leaf);
                    check(send_value(fd, std::holds_alternative<std::monostate>(renewal)),
                          "renewal reply failed");
                } else {
                    const auto issuer = command == 'i' ? fixture.credential(true, 6).issue_leaf
                                                       : foreign.credential(true, 4).issue_leaf;
                    const auto failed = listener->renew(issuer);
                    check(send_value(fd,
                                     failed == ngen::Result<std::monostate>{ngen::Error::invalid}),
                          "invalid renewal reply failed");
                }
            }
            std::this_thread::sleep_for(2ms);
        }
    });
    check(receive_value<char>(server.channel) == 'r', "renewal server was not ready");
    auto client = connect_admitted(fixture.credential(false, 5), port);
    for (const char command : {'i', 'f', 'n'}) {
        check(send_value(server.channel, command) && receive_value<bool>(server.channel),
              "listener renewal did not enforce the original identity and root");
    }
    check(client->poll() == ClientStatus::admitted, "renewal revoked the active client early");
    const auto expiry = std::chrono::steady_clock::now() + 7s;
    while (client->poll() == ClientStatus::admitted && std::chrono::steady_clock::now() < expiry)
        std::this_thread::sleep_for(10ms);
    check(client->poll() == ClientStatus::closed,
          "renewal silently extended the negotiated peer leaf");
    client.reset();
    const auto leave = std::chrono::steady_clock::now() + 2s;
    while (inspect(server).active && std::chrono::steady_clock::now() < leave)
        std::this_thread::sleep_for(5ms);
    check(inspect(server).active == 0, "the old admission did not retire");
    client = connect_admitted(fixture.credential(false, 5), port);
    check(inspect(server).admitted == 2, "fresh reconnect could not use the renewed listener leaf");
    client.reset();
    server.finish();
}

void replication_over_udp() {
    namespace rep = ngen::net::replication;
    static_assert(rep::max_payload <= ngen::net::payload_capacity);
    const Fixture fixture;
    const auto port = free_port();
    Child server([&](int fd) {
        struct Events final : ngen::net::ListenerEvents {
            static rep::Sender fresh() { return rep::Sender({12, 100, 92}); }
            rep::Sender sender = fresh();
            ngen::net::Peer peer{};
            unsigned accepted{};
            void joined(ngen::net::Peer joined) noexcept override {
                sender = fresh();
                peer = joined;
            }
            void left(ngen::net::Peer departed) noexcept override {
                if (departed == peer)
                    peer = {};
            }
            void received(ngen::net::Peer from,
                          std::span<const unsigned char> bytes) noexcept override {
                if (from == peer && std::holds_alternative<std::monostate>(sender.feedback(bytes)))
                    ++accepted;
            }
        } events;
        constexpr std::array<std::uint64_t, 1> approved{5};
        auto listener = std::get<std::unique_ptr<Listener>>(
            Listener::open(fixture.credential(true, 4), port, approved, 1, &events));
        check(send_value(fd, 'r'), "replication listener readiness failed");
        std::uint64_t tick = 0;
        for (;;) {
            static_cast<void>(listener->poll());
            if (control_ready(fd)) {
                const auto command = receive_value<char>(fd);
                if (command == 'q')
                    break;
                if (command == 't') {
                    ++tick;
                    std::array<rep::Candidate, rep::candidate_capacity> crowded{};
                    crowded[0] = {12, {}};
                    crowded[1] = {7, {200, 0, 0}, true};
                    for (std::size_t index = 2; index < crowded.size(); ++index)
                        crowded[index] = {18 + index, {static_cast<std::int32_t>(index), 0, 0}};
                    if (tick > 1)
                        crowded[2].position_mm[0] = 101;
                    const auto frame = std::get<rep::Frame>(events.sender.publish({tick}, crowded));
                    check(std::holds_alternative<std::monostate>(
                              listener->send(events.peer, frame.bytes())),
                          "replication send failed");
                } else {
                    check(command == 'f' && send_value(fd, events.accepted),
                          "feedback count failed");
                }
            }
            std::this_thread::sleep_for(2ms);
        }
    });
    check(receive_value<char>(server.channel) == 'r', "replication server was not ready");
    auto client = connect_admitted(fixture.credential(false, 5), port);
    rep::Receiver receiver(12);
    const auto next = [&]() {
        check(send_value(server.channel, 't'), "replication tick command failed");
        return receive_payload<rep::Feedback>(*client,
                                              [&](auto bytes) { return receiver.apply(bytes); });
    };
    const auto acknowledge = [&](rep::Feedback feedback, unsigned expected) {
        check(std::holds_alternative<std::monostate>(client->send(rep::encode(feedback))),
              "replication feedback send failed");
        const auto end = std::chrono::steady_clock::now() + 3s;
        while (std::chrono::steady_clock::now() < end) {
            check(send_value(server.channel, 'f'), "feedback query failed");
            if (receive_value<unsigned>(server.channel) == expected)
                return;
            std::this_thread::sleep_for(2ms);
        }
        throw std::runtime_error("replication feedback timed out");
    };
    const auto initial = next();
    check(initial == rep::Feedback{{1}, rep::Response::applied} &&
              receiver.view().items[2].id == 20,
          "initial interest view did not fit the budget");
    acknowledge(initial, 1);
    receiver = rep::Receiver(12); // Lose the acknowledged baseline on the same connection.
    const auto missing = next();
    check(missing == rep::Feedback{{2}, rep::Response::refresh} && receiver.view().count == 0,
          "delta without a known baseline changed the view");
    acknowledge(missing, 2);
    check(next() == rep::Feedback{{3}, rep::Response::applied}, "full refresh failed");
    const auto recovered = receiver.view();
    check(recovered.count == 3 && recovered.items[0].id == 7 && recovered.items[1].id == 12 &&
              recovered.items[2].id == 21,
          "refresh omitted critical state or kept a leaver");
    client.reset();
    server.finish();
}

#if defined(NGEN_NET_PILOT_TEST)
void pilot_over_udp() {
    namespace pilot = ngen::net::pilot;
    const Fixture fixture;
    const auto port = free_port();
    Child listener([&](int fd) {
        using ngen::server::PilotServer;
        auto opened = PilotServer::open(fixture.credential(true, 4), port, {5, 12});
        auto *value = std::get_if<std::unique_ptr<PilotServer>>(&opened);
        check(value != nullptr, "pilot server could not start");
        check(send_value(fd, 'r'), "pilot server could not report readiness");
        for (;;) {
            const auto state = (*value)->poll();
            if (control_ready(fd)) {
                const auto cmd = receive_value<char>(fd);
                if (cmd == 'q')
                    break;
                if (cmd == 't') {
                    check(std::holds_alternative<std::monostate>((*value)->step()),
                          "pilot server tick failed");
                    check(send_value(fd, 't'), "pilot server did not report its step");
                } else {
                    check(cmd == 's' && send_value(fd, state), "pilot server status failed");
                }
            }
            std::this_thread::sleep_for(2ms);
        }
    });
    check(receive_value<char>(listener.channel) == 'r', "pilot server was not ready");
    const auto connect = [&]() { return connect_admitted(fixture.credential(false, 5), port); };
    const auto receive = []<class T>(Client &client,
                                     ngen::Result<T> (*decode)(std::span<const unsigned char>)) {
        return receive_payload<T>(client, decode);
    };
    const auto send = [](Client &client, std::span<const unsigned char> frame) {
        check(std::holds_alternative<std::monostate>(client.send(frame)), "pilot send failed");
    };
    auto client = connect();
    std::array<unsigned char, ngen::net::payload_capacity - 1> short_buffer{};
    check(client->receive(short_buffer) == ngen::Result<std::size_t>{ngen::Error::capacity},
          "undersized receive buffer accepted");
    const auto initial = receive(*client, pilot::decode_snapshot);
    constexpr std::array<unsigned char, ngen::net::payload_capacity + 1> oversized{};
    check(client->send(oversized) == ngen::Result<std::monostate>{ngen::Error::invalid},
          "oversized frame entered the transport queue");
    check(initial.lease.vessel == 12 && initial.applied_sequence == 0,
          "joining snapshot did not identify the server-controlled vessel");
    const pilot::Input input{initial.lease, ngen::Tick{initial.tick.value + 1}, 1, {1, 0, 0}, {},
                             false};
    const auto wire = std::get<pilot::InputWire>(pilot::encode(input));
    // A well-formed server snapshot is still not an input packet.
    send(*client, std::get<pilot::SnapshotWire>(pilot::encode(initial)));
    check(receive(*client, pilot::decode_receipt).verdict == pilot::Verdict::malformed,
          "client snapshot passed command ingress");
    send(*client, wire);
    send(*client, wire);
    check(receive(*client, pilot::decode_receipt) ==
              pilot::Receipt{initial.tick, input.sequence, pilot::Verdict::replay},
          "duplicate staged input was not rejected");
    check(send_value(listener.channel, 't') && receive_value<char>(listener.channel) == 't',
          "could not advance the owner tick");
    check(receive(*client, pilot::decode_receipt) ==
              pilot::Receipt{input.tick, input.sequence, pilot::Verdict::applied},
          "applied receipt did not follow the owner tick");
    const auto moved = receive(*client, pilot::decode_snapshot);
    check(moved.position_metres[0] > initial.position_metres[0] && moved.tick == input.tick &&
              moved.applied_sequence == input.sequence,
          "server did not publish native motion and its input acknowledgment");

    client.reset();
    const auto leave_deadline = std::chrono::steady_clock::now() + 2s;
    while (inspect(listener).active != 0 && std::chrono::steady_clock::now() < leave_deadline)
        std::this_thread::sleep_for(2ms);
    check(inspect(listener).active == 0, "old pilot connection was not retired");
    client = connect();
    const auto resumed = receive(*client, pilot::decode_snapshot);
    check(resumed.lease.version > initial.lease.version && resumed.tick == moved.tick &&
              resumed.position_metres == moved.position_metres && resumed.applied_sequence == 0,
          "reconnect reset native state or reused the previous lease");
    send(*client, wire);
    check(receive(*client, pilot::decode_receipt).verdict == pilot::Verdict::denied,
          "previous connection lease was accepted after reconnect");
    client.reset();
    listener.finish();
}

using BenchClock = std::chrono::steady_clock;
namespace bench_pilot = ngen::net::pilot;
namespace bench_rep = ngen::net::replication;
constexpr std::uint64_t bench_hz = 60, bench_lead = 8, bench_first_id = 100;
constexpr auto bench_interval = std::chrono::nanoseconds(1'000'000'000 / bench_hz);
constexpr std::array bench_wall{ngen::physics::Box{{1, 12, 12}, {6, 0, 0}, 1000, false}};

std::span<const ngen::physics::Box> bench_obstacles(std::size_t slot) {
    return slot % 8 == 0 ? std::span<const ngen::physics::Box>{bench_wall}
                         : std::span<const ngen::physics::Box>{};
}

ngen::flight::Pilot bench_intent(std::size_t slot, ngen::Tick tick) {
    if (!bench_obstacles(slot).empty())
        return {{1, 0, 0}, {}, false};
    const auto phase = (tick.value / bench_hz) % 6;
    constexpr std::array forces{1.F, -1.F, 0.F, -1.F, 1.F, 0.F};
    return {{forces.at(phase), 0, 0}, {}, phase % 3 == 2};
}

// Balance wall contacts (every eighth slot) across both jurisdictions.
bool protected_slot(std::size_t slot) { return slot % 2 == slot / 8 % 2; }

// Independent three-seat encounters share the owner thread, not the lifetime
// of a pilot's flight lease. A new fixture begins every twelve seconds.
constexpr auto security_cycle = 12 * bench_hz;
struct SecurityLoad {
    std::optional<ngen::security::Encounter> game;
    ngen::security::Control actor{};
    bool arrived{};
    std::size_t rules{}, refused{};

    // The periodic owner attempts one more hostile action against a full
    // record set. Lost ships may not act even when history is full.
    void periodic(bool guarded) {
        using namespace ngen::security;
        using ngen::combat::Ship;
        if (!game)
            throw std::logic_error("rule without a security encounter");
        const bool lost = guarded && game->boundary().tick.value >= 602;
        const auto result = game->act(actor, game->boundary(), {Source::tractor, Ship::rival});
        const auto reason = lost ? ngen::Error::invalid : ngen::Error::capacity;
        check(result == ngen::Result<Verdict>{reason}, "security overload accepted work");
        check(game->crimes().size() == (guarded ? 8U : 0U) &&
                  game->traces().size() == (guarded ? 7U : 8U),
              "saturated history changed");
        ++rules;
        refused += !lost;
    }

    void advance(std::uint64_t step, bool guarded) {
        using namespace ngen::security;
        using ngen::combat::Ship;
        const auto tick = (step - 1) % security_cycle + 1;
        if (tick == 1) {
            game.emplace();
            actor = std::get<Control>(game->connect(Ship::player));
            if (!guarded) {
                const auto rival = std::get<Control>(game->connect(Ship::rival));
                const auto third = std::get<Control>(game->connect(Ship::bystander));
                for (const auto pilot : {actor, rival, third})
                    check(std::holds_alternative<Boundary>(game->cross(pilot, game->boundary(), 2)),
                          "lawless admission failed");
            }
            arrived = false;
            return;
        }
        if (!game)
            throw std::logic_error("missing security encounter");
        check(std::holds_alternative<Boundary>(game->advance({tick})), "security clock failed");
        if (tick == 2) {
            const auto order =
                game->act(actor, game->boundary(), {Source::drone, Ship::rival, Spread::chain});
            check(order == ngen::Result<Verdict>{guarded ? Verdict::crime : Verdict::lawless},
                  "unexpected chain verdict");
        } else if (tick >= 3 && tick <= (guarded ? 8U : 9U)) {
            // The protected chain needs two cases, but only one trace.
            const auto tug = game->act(actor, game->boundary(), {Source::tractor, Ship::rival});
            check(tug == ngen::Result<Verdict>{guarded ? Verdict::crime : Verdict::lawless},
                  "unexpected tractor verdict");
        }
        const auto police = game->response(Ship::player);
        arrived = police && police->arrived.value && !police->resolved.value;
        if (tick == security_cycle) {
            const auto health = game->health();
            check(health.rival.hull == 80 && health.bystander.hull == 80 &&
                      health.player.hull == (guarded ? 0U : 100U) && !game->response(Ship::rival) &&
                      !game->response(Ship::bystander),
                  "unexpected security losses");
            check(guarded ? police == Response{{2}, {302}, {602}} : !police,
                  "wrong enforcement timeline");
        }
    }
};

struct BenchSeat {
    std::unique_ptr<ngen::server::PilotAuthority> authority;
    SecurityLoad load;
    std::optional<bench_rep::Sender> replication;
    ngen::net::Peer peer{};
    std::uint64_t applied{}, rejected{}, stale{}, sent_bytes{}, received_bytes{}, last{};
    std::size_t max_pending{}, max_unacknowledged{};
    std::optional<bench_pilot::Snapshot> final;
};

struct BenchEvents final : ngen::net::ListenerEvents {
    std::array<BenchSeat, ngen::net::connection_capacity> seats{};
    Listener *listener{};
    bool failed{};

    BenchSeat *find(ngen::net::Peer peer) noexcept {
        if (peer.identity < bench_first_id || peer.identity - bench_first_id >= seats.size())
            return nullptr;
        return &seats[peer.identity - bench_first_id];
    }
    void send(BenchSeat &seat, std::span<const unsigned char> bytes) noexcept {
        const auto queued = listener->send(seat.peer, bytes);
        if (std::holds_alternative<ngen::Error>(queued))
            failed = true;
        else
            seat.sent_bytes += bytes.size();
    }
    void snapshot(BenchSeat &seat, const bench_pilot::Snapshot &state) noexcept {
        const auto encoded = bench_pilot::encode(state);
        if (const auto *frame = std::get_if<bench_pilot::SnapshotWire>(&encoded))
            send(seat, *frame);
        else
            failed = true;
    }
    void joined(ngen::net::Peer peer) noexcept override {
        auto *seat = find(peer);
        if (!seat || !seat->authority) {
            failed = true;
            return;
        }
        const auto grant = seat->authority->grant(peer);
        const auto *state = std::get_if<bench_pilot::Snapshot>(&grant);
        if (!state) {
            failed = true;
            return;
        }
        seat->peer = peer;
        seat->last = 0;
        seat->replication.emplace(bench_rep::Interest{state->lease.vessel, 1000, 92});
        snapshot(*seat, *state);
    }
    void left(ngen::net::Peer peer) noexcept override {
        if (auto *seat = find(peer); seat && seat->authority && seat->peer == peer) {
            seat->authority->revoke(peer);
            seat->peer = {};
            seat->replication.reset();
        }
    }
    void received(ngen::net::Peer peer, std::span<const unsigned char> bytes) noexcept override {
        auto *seat = find(peer);
        if (!seat || !seat->authority || seat->peer != peer) {
            failed = true;
            return;
        }
        seat->received_bytes += bytes.size();
        if (bytes.size() == bench_rep::FeedbackWire{}.size() && seat->replication) {
            static_cast<void>(seat->replication->feedback(bytes));
            return;
        }
        if (const auto receipt = seat->authority->submit(peer, bytes)) {
            ++seat->rejected;
            if (receipt->verdict == bench_pilot::Verdict::denied)
                ++seat->stale;
        }
    }
};

struct BenchReport {
    bench_pilot::Snapshot state;
    std::size_t samples{}, corrections{}, replication{}, refreshes{}, admissions{}, peak_pending{};
    std::size_t police_views{};
    double correction_p95{}, correction_p99{}, correction_max{};
    std::uint64_t issued{}, sent_bytes{}, received_bytes{};
    unsigned rtt_p50{}, rtt_p95{}, rtt_p99{}, reconnect_ms{};
    std::size_t max_pending{}, max_unacknowledged{};
};

void bench_client(int fd, const Fixture &fixture, std::uint16_t port, BenchClock::time_point start,
                  std::size_t slot, std::chrono::seconds duration, bool security) {
    using ngen::client::PilotPrediction;
    const auto seconds = static_cast<std::uint64_t>(duration.count());
    const auto stop = start + duration;
    const auto safety_deadline = stop + 10s;
    const auto final_tick = 1 + seconds * bench_hz + ngen::server::InputWindow::capacity;
    const auto vessel = bench_first_id + slot;
    std::unique_ptr<Client> endpoint;
    std::unique_ptr<PilotPrediction> predictor;
    std::optional<bench_rep::Receiver> replica;
    std::optional<bench_pilot::Input> last;
    auto attempt = BenchClock::now();
    auto lost = attempt;
    BenchReport report{};
    std::vector<double> distances;
    std::vector<unsigned> round_trips;
    const auto sample_capacity = static_cast<std::size_t>(seconds) * 12U + 32U;
    distances.reserve(sample_capacity);
    round_trips.reserve(sample_capacity);
    for (bool reported = false; !reported;) {
        const auto now = BenchClock::now();
        check(now < safety_deadline, "benchmark client did not converge before its deadline");
        if (!endpoint && now >= attempt) {
            auto opened = Client::connect(fixture.credential(false, vessel, 285), port, 4);
            if (auto *next = std::get_if<std::unique_ptr<Client>>(&opened))
                endpoint = std::move(*next);
            attempt = now + 100ms;
        }
        if (!endpoint) {
            std::this_thread::sleep_for(1ms);
            continue;
        }
        const auto status = endpoint->poll();
        if (status == ClientStatus::closed) {
            if (predictor)
                lost = now;
            endpoint.reset();
            predictor.reset();
            replica.reset();
            continue;
        }
        if (status == ClientStatus::pending) {
            std::this_thread::sleep_for(1ms);
            continue;
        }
        const auto send = [&](std::span<const unsigned char> bytes) {
            const auto accepted = endpoint->send(bytes);
            if (std::holds_alternative<std::monostate>(accepted)) {
                report.sent_bytes += bytes.size();
                return true;
            }
            return false;
        };
        for (unsigned budget = 0; budget < 16; ++budget) {
            std::array<unsigned char, ngen::net::payload_capacity> buffer{};
            const auto available = endpoint->receive(buffer);
            const auto *count = std::get_if<std::size_t>(&available);
            if (!count || !*count)
                break;
            report.received_bytes += *count;
            const auto frame = std::span{buffer}.first(*count);
            const auto decoded = bench_pilot::decode_snapshot(frame);
            if (const auto *state = std::get_if<bench_pilot::Snapshot>(&decoded)) {
                if (!predictor) {
                    if (last) {
                        const auto stale =
                            std::get<bench_pilot::InputWire>(bench_pilot::encode(*last));
                        static_cast<void>(send(stale));
                    }
                    predictor = std::get<std::unique_ptr<PilotPrediction>>(
                        PilotPrediction::open(*state, bench_obstacles(slot)));
                    replica.emplace(vessel);
                    report.state = *state;
                    ++report.admissions;
                    if (report.admissions > 1)
                        report.reconnect_ms = std::max(
                            report.reconnect_ms,
                            static_cast<unsigned>(
                                std::chrono::duration_cast<std::chrono::milliseconds>(now - lost)
                                    .count()));
                } else {
                    const auto correction = predictor->reconcile(*state);
                    if (const auto *accepted = std::get_if<ngen::client::Correction>(&correction)) {
                        report.state = *state;
                        ++report.corrections;
                        if (accepted->metres && now >= start + 1s) {
                            check(distances.size() < sample_capacity,
                                  "correction sample capacity exceeded");
                            distances.push_back(accepted->metres.value_or(0));
                        }
                        const auto sample = endpoint->sample();
                        if (const auto *queue = std::get_if<ngen::net::QueueSample>(&sample)) {
                            check(round_trips.size() < sample_capacity,
                                  "RTT sample capacity exceeded");
                            round_trips.push_back(queue->round_trip_ms);
                            report.max_pending = std::max(report.max_pending, queue->pending_bytes);
                            report.max_unacknowledged =
                                std::max(report.max_unacknowledged, queue->unacknowledged_bytes);
                        }
                    } else {
                        check(std::get<ngen::Error>(correction) == ngen::Error::stale,
                              "benchmark client rejected an authoritative snapshot");
                    }
                }
                if (state->tick.value == final_tick) {
                    check(predictor->predicted() == *state, "benchmark had permanent divergence");
                    reported = true;
                    break;
                }
            } else if (replica) {
                const auto feedback = replica->apply(frame);
                if (const auto *value = std::get_if<bench_rep::Feedback>(&feedback)) {
                    if (value->response == bench_rep::Response::applied) {
                        ++report.replication;
                        if (security) {
                            const auto view = replica->view();
                            const auto items = std::span{view.items}.first(view.count);
                            const auto police =
                                std::ranges::find(items, 1002, &bench_rep::EntityState::id);
                            // The pilot started at tick 1 before the first measured step.
                            const auto phase = (value->tick.value - 2) % security_cycle + 1;
                            const bool due = protected_slot(slot) && phase >= 302 && phase < 602;
                            check(due ? police != items.end() &&
                                            police->priority == bench_rep::Priority::threat
                                      : police == items.end(),
                                  "wrong police interest window");
                            report.police_views += due;
                        }
                    }
                    report.refreshes += value->response == bench_rep::Response::refresh;
                    static_cast<void>(send(bench_rep::encode(*value)));
                }
            }
        }
        if (predictor && now >= start && now < stop) {
            const auto target =
                2 + static_cast<std::uint64_t>((now - start) / bench_interval) + bench_lead;
            auto predicted = predictor->predicted();
            for (unsigned budget = 0; predicted.tick.value < target && budget < 16; ++budget) {
                const bool newest = predicted.tick.value + 1 == target;
                const auto advanced = predictor->predict(
                    newest ? bench_intent(slot, ngen::Tick{target}) : ngen::flight::Pilot{});
                const auto *input = std::get_if<bench_pilot::Input>(&advanced);
                if (!input)
                    break;
                predicted = predictor->predicted();
                report.peak_pending = std::max(
                    report.peak_pending,
                    static_cast<std::size_t>(predicted.tick.value - report.state.tick.value));
                if (newest && send(std::get<bench_pilot::InputWire>(bench_pilot::encode(*input)))) {
                    last = *input;
                    ++report.issued;
                }
            }
        }
        std::this_thread::sleep_for(1ms);
    }
    report.samples = distances.size();
    if (!distances.empty()) {
        std::ranges::sort(distances);
        report.correction_p95 = distances.at((distances.size() * 95 + 99) / 100 - 1);
        report.correction_p99 = distances.at((distances.size() * 99 + 99) / 100 - 1);
        report.correction_max = distances.back();
    }
    if (!round_trips.empty()) {
        std::ranges::sort(round_trips);
        report.rtt_p50 = round_trips.at((round_trips.size() * 50 + 99) / 100 - 1);
        report.rtt_p95 = round_trips.at((round_trips.size() * 95 + 99) / 100 - 1);
        report.rtt_p99 = round_trips.at((round_trips.size() * 99 + 99) / 100 - 1);
    }
    check(send_value(fd, report), "benchmark client report failed");
    check(receive_value<char>(fd) == 'q', "benchmark client stop command failed");
}

struct Samples {
    explicit Samples(std::size_t count) { times.reserve(count); }
    std::vector<long long> times;

    void record(BenchClock::duration duration) {
        times.push_back(std::chrono::duration_cast<std::chrono::nanoseconds>(duration).count());
    }
    void report(const char *name) {
        std::ranges::sort(times);
        const auto quantile = [&](std::size_t percentile) {
            return times.at((times.size() * percentile + 99) / 100 - 1);
        };
        std::printf("work=%s samples=%zu p50_ns=%lld p95_ns=%lld p99_ns=%lld peak_ns=%lld\n", name,
                    times.size(), quantile(50), quantile(95), quantile(99), times.back());
    }
};

int adverse(unsigned seconds, unsigned clients, unsigned rotate, bool security) {
    check(!security || (seconds % 12 == 0 && clients % 2 == 0),
          "security requires complete 12-second cycles and paired domains");
    check(seconds >= 3 && seconds <= 1800 && clients > 1 && rotate >= 3 && rotate <= 240 &&
              clients <= ngen::net::connection_capacity,
          "benchmark bounds: 3–1800 seconds, 2–32 clients");
    const Fixture fixture;
    const auto port = free_port();
    const auto start = BenchClock::now() + 4s;
    std::array<std::uint64_t, ngen::net::connection_capacity> approved{};
    const auto identities = std::span{approved}.first(clients);
    std::vector<std::unique_ptr<Child>> children;
    children.reserve(clients);
    for (std::size_t index = 0; index < identities.size(); ++index) {
        identities[index] = bench_first_id + index;
        children.push_back(std::make_unique<Child>([&, index](int fd) {
            bench_client(fd, fixture, port, start, index, std::chrono::seconds(seconds), security);
        }));
    }
    BenchEvents events;
    std::uint64_t instance{};
    check(RAND_bytes(reinterpret_cast<unsigned char *>(&instance), sizeof(instance)) == 1 &&
              instance,
          "benchmark cannot identify the authority instance");
    for (std::size_t index = 0; index < identities.size(); ++index) {
        const auto id = identities[index];
        events.seats[index].authority = std::get<std::unique_ptr<ngen::server::PilotAuthority>>(
            ngen::server::PilotAuthority::create({id, id}, {instance}, bench_obstacles(index),
                                                 {ngen::server::InputWindow::capacity}));
    }
    auto listener = std::get<std::unique_ptr<Listener>>(
        Listener::open(fixture.credential(true, 4, 285), port, identities, clients, &events));
    events.listener = listener.get();
    auto state = listener->poll();
    while (BenchClock::now() < start) {
        state = listener->poll();
        std::this_thread::sleep_for(1ms);
    }
    check(state.active == clients && !events.failed, "benchmark did not admit all clients");
    auto due = start;
    std::uint64_t peak_tick_us{}, peak_late_us{};
    unsigned net_rotations{};
    const auto steps = seconds * bench_hz;
    const auto end = steps + ngen::server::InputWindow::capacity;
    Samples flight{security ? steps : 0}, encounters{security ? steps : 0};
    Samples periodic{security ? seconds : 0}, coincident{security ? seconds : 0};
    std::size_t over_budget{}, late_finish{};
    std::vector<std::uint64_t> tick_work;
    tick_work.reserve(end);
    for (std::uint64_t step = 1; step <= end; ++step, due += bench_interval) {
        while (BenchClock::now() < due) {
            static_cast<void>(listener->poll());
            std::this_thread::sleep_for(1ms);
        }
        const auto tick_start = BenchClock::now();
        peak_late_us = std::max(
            peak_late_us,
            static_cast<std::uint64_t>(
                std::chrono::duration_cast<std::chrono::microseconds>(tick_start - due).count()));
        // Renew before expiry. Each client reconnects in a separate tick.
        const std::uint64_t rotation_period = rotate * bench_hz;
        const auto phase = step % rotation_period;
        if (step >= rotation_period &&
            step - phase + static_cast<std::uint64_t>(clients) * 6 + 2 * bench_hz < end) {
            if (!phase) {
                ++net_rotations;
                check(std::holds_alternative<std::monostate>(
                          listener->renew(fixture.credential(true, 4, 285).issue_leaf)),
                      "listener renewal failed");
            }
            if (phase >= 6 && phase % 6 == 0 && phase / 6 <= clients) {
                auto &seat = events.seats.at(phase / 6 - 1);
                if (seat.peer.admission)
                    listener->disconnect(seat.peer);
            }
        }
        static_cast<void>(listener->poll());
        const bool measured = security && step <= steps;
        const auto before_security = measured ? BenchClock::now() : tick_start;
        if (measured)
            for (std::size_t index = 0; index < identities.size(); ++index)
                events.seats[index].load.advance(step, protected_slot(index));
        const auto after_security = measured ? BenchClock::now() : tick_start;
        for (std::size_t index = 0; index < identities.size(); ++index) {
            auto &seat = events.seats[index];
            const auto advanced = std::get<ngen::server::PilotTick>(seat.authority->step());
            if (advanced.receipt) {
                check(advanced.receipt->sequence > seat.last,
                      "benchmark applied a duplicate sequence");
                seat.last = advanced.receipt->sequence;
                ++seat.applied;
            }
            if (advanced.snapshot && (step % 6 == 0 || step == end)) {
                events.snapshot(seat, *advanced.snapshot);
                const auto sample = listener->sample(seat.peer);
                if (const auto *queue = std::get_if<ngen::net::QueueSample>(&sample)) {
                    seat.max_pending = std::max(seat.max_pending, queue->pending_bytes);
                    seat.max_unacknowledged =
                        std::max(seat.max_unacknowledged, queue->unacknowledged_bytes);
                }
            }
            if (advanced.snapshot && step % 15 == 0 && seat.replication) {
                const auto own = advanced.snapshot->lease.vessel;
                const auto marker = static_cast<std::int32_t>(step % 100 < 50 ? 300 : 3000);
                const std::array world{bench_rep::Candidate{own, {}},
                                       bench_rep::Candidate{1000, {2000, 0, 0}, true},
                                       bench_rep::Candidate{1001, {marker, 0, 0}},
                                       bench_rep::Candidate{1002, {4000, 0, 0}, true}};
                const auto visible = std::span{world}.first(seat.load.arrived ? 4U : 3U);
                const auto published = std::get<bench_rep::Frame>(
                    seat.replication->publish(advanced.snapshot->tick, visible));
                events.send(seat, published.bytes());
            }
            if (step == end)
                seat.final = advanced.snapshot;
        }
        const bool rule_tick = measured && step % bench_hz == 0;
        const auto before_rules = rule_tick ? BenchClock::now() : tick_start;
        if (rule_tick)
            for (std::size_t index = 0; index < identities.size(); ++index)
                events.seats[index].load.periodic(protected_slot(index));
        const auto finished = BenchClock::now();
        const auto work = finished - tick_start;
        if (measured) {
            const auto security_work = after_security - before_security;
            const auto rule_work = rule_tick ? finished - before_rules : BenchClock::duration{};
            flight.record(work - security_work - rule_work);
            encounters.record(security_work);
            if (rule_tick) {
                periodic.record(rule_work);
                coincident.record(work);
            }
            over_budget += work > bench_interval;
            late_finish += finished > due + bench_interval;
        }
        const auto work_us = static_cast<std::uint64_t>(
            std::chrono::duration_cast<std::chrono::microseconds>(work).count());
        peak_tick_us = std::max(peak_tick_us, work_us);
        tick_work.push_back(work_us);
        check(!events.failed, "benchmark output could not be queued");
    }
    const auto measured_us =
        std::chrono::duration_cast<std::chrono::microseconds>(BenchClock::now() - start).count();
    const auto drain = BenchClock::now() + 500ms;
    while (BenchClock::now() < drain) {
        static_cast<void>(listener->poll());
        std::this_thread::sleep_for(1ms);
    }
    for (std::size_t index = 0; index < identities.size(); ++index) {
        auto &seat = events.seats[index];
        const auto client = receive_value<BenchReport>(children[index]->channel);
        check(seat.final == client.state, "benchmark final client/server states differ");
        check(client.issued >= seconds * bench_hz * 3 / 4 &&
                  seat.applied > seconds * bench_hz / 2 &&
                  client.replication >= static_cast<std::size_t>(seconds) * 2 &&
                  client.samples >= static_cast<std::size_t>(seconds) * 5,
              "benchmark did not exercise enough applied flight and replication");
        check(client.admissions >= net_rotations + 1 && seat.stale >= net_rotations,
              "benchmark did not complete renewed admissions and reject old leases");
        if (security) {
            check(protected_slot(index) ? client.police_views >= seconds : client.police_views == 0,
                  "missing protected response or police seen in lawless space");
            const auto expected = protected_slot(index) ? seconds / 12 * 10 : seconds;
            check(seat.load.rules == seconds && seat.load.refused == expected,
                  "missing periodic checks or capacity refusals");
            std::printf("security_peer=%zu police_views=%zu rules=%zu full=%zu\n", index,
                        client.police_views, seat.load.rules, seat.load.refused);
        }
        if (bench_obstacles(index).empty())
            check(client.correction_p95 < .5, "free-flight p95 correction exceeds 0.5 metres");
        std::printf("peer=%zu fixture=%s issued=%llu applied=%llu rejected=%llu stale=%llu "
                    "admissions=%zu samples=%zu corrections=%zu p95_m=%.8g p99_m=%.8g max_m=%.8g "
                    "replication=%zu refreshes=%zu peak_pending_ticks=%zu "
                    "server_rx=%llu server_tx=%llu client_rx=%llu client_tx=%llu "
                    "server_pending_bytes=%zu server_unacknowledged_bytes=%zu "
                    "client_pending_bytes=%zu client_unacknowledged_bytes=%zu "
                    "rtt_p50_ms=%u rtt_p95_ms=%u rtt_p99_ms=%u max_reconnect_ms=%u\n",
                    index, bench_obstacles(index).empty() ? "free" : "wall",
                    static_cast<unsigned long long>(client.issued),
                    static_cast<unsigned long long>(seat.applied),
                    static_cast<unsigned long long>(seat.rejected),
                    static_cast<unsigned long long>(seat.stale), client.admissions, client.samples,
                    client.corrections, client.correction_p95, client.correction_p99,
                    client.correction_max, client.replication, client.refreshes,
                    client.peak_pending, static_cast<unsigned long long>(seat.received_bytes),
                    static_cast<unsigned long long>(seat.sent_bytes),
                    static_cast<unsigned long long>(client.received_bytes),
                    static_cast<unsigned long long>(client.sent_bytes), seat.max_pending,
                    seat.max_unacknowledged, client.max_pending, client.max_unacknowledged,
                    client.rtt_p50, client.rtt_p95, client.rtt_p99, client.reconnect_ms);
        children[index]->finish();
    }
    if (security) {
        flight.report("flight_net");
        encounters.report("encounters");
        periodic.report("rules");
        coincident.report("coincident");
        std::printf("security_steps=%llu over_budget=%zu late_finish=%zu encounter_bytes=%zu\n",
                    static_cast<unsigned long long>(steps), over_budget, late_finish,
                    sizeof(ngen::security::Encounter));
        check(over_budget * 100 <= steps, "security work missed the 60 Hz p99 budget");
    }
    std::ranges::sort(tick_work);
    const auto tick_p99 = tick_work.at((tick_work.size() * 99 + 99) / 100 - 1);
    check(tick_p99 <= 25'000, "benchmark missed the tick work p99 budget");
    std::printf("benchmark clients=%u requested_seconds=%u elapsed_us=%lld rotations=%u "
                "p99_tick_us=%llu peak_tick_us=%llu peak_late_us=%llu\n",
                clients, seconds, static_cast<long long>(measured_us), net_rotations,
                static_cast<unsigned long long>(tick_p99),
                static_cast<unsigned long long>(peak_tick_us),
                static_cast<unsigned long long>(peak_late_us));
    return 0;
}

unsigned parse_number(std::string_view text) {
    unsigned value{};
    const auto parsed = std::from_chars(text.data(), text.data() + text.size(), value);
    check(parsed.ec == std::errc{} && parsed.ptr == text.data() + text.size(),
          "invalid benchmark number");
    return value;
}
#endif
} // namespace

int main(int argc, char **argv) try {
#if defined(NGEN_NET_PILOT_TEST)
    if (argc == 2 && (std::string_view{argv[1]} == "--recovery" ||
                      std::string_view{argv[1]} == "--recovery-ledger")) {
        encounter_recovery(std::string_view{argv[1]} == "--recovery-ledger");
        return 0;
    }
    if (argc == 2 && std::string_view{argv[1]} == "--encounter-maintenance") {
        encounter_restart(true);
        return 0;
    }
    if (argc == 4 || argc == 5) {
        const std::string_view mode{argv[1]};
        if (mode == "--adverse" || mode == "--security")
            return adverse(parse_number(argv[2]), parse_number(argv[3]),
                           argc == 5 ? parse_number(argv[4]) : 240, mode == "--security");
    }
#else
    static_cast<void>(argv);
#endif
    check(argc == 1, "unexpected session fixture argument");
#if defined(NGEN_NET_PILOT_TEST)
    encounter_restart(false);
#endif
    run();
#if defined(NGEN_NET_PILOT_TEST)
    pilot_over_udp();
#endif
    replication_over_udp();
    renew_listener_leaf();
    std::puts("Authenticated loopback admission, reconnect, renewal and replication passed");
    return 0;
} catch (const std::exception &error) {
    std::fprintf(stderr, "Session fixture: %s\n", error.what());
    return 1;
}
