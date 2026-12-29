#include "client/region_route.hpp"
#include "encounter_retention.hpp"
#include "region_probe.hpp"
#include <cmath>

namespace ngen::test::region {
namespace {
using namespace loopback;
using client::RegionOwner;
namespace pilot = net::pilot;
namespace rep = net::replication;
constexpr std::array approved{seats[0].identity, seats[1].identity};
constexpr RegionOwner original{transfer.region, transfer.epoch, 4, 11, {1}};
constexpr RegionOwner moved{transfer.region, transfer.epoch + 1, 5, 12, {3}};
constexpr RegionOwner cancelled{transfer.region, transfer.epoch + 1, 4, 13, {3}};

// Each authenticated client acknowledges the full view, then flies one tick.
struct Events final : net::ListenerEvents {
    std::array<net::Peer, 2> peers{};
    std::array<rep::Sender, 2> senders{rep::Sender({seats[0].vessel, 10000}),
                                       rep::Sender({seats[1].vessel, 10000})};
    std::array<pilot::InputWire, 2> inputs{};
    std::array<unsigned, 2> received_count{};
    bool failed{};

    void joined(net::Peer peer) noexcept override {
        peers[peer.identity == approved[0] ? 0 : 1] = peer;
    }
    void left(net::Peer) noexcept override { failed = true; }
    void received(net::Peer peer, std::span<const unsigned char> frame) noexcept override {
        const auto i = peer.identity == approved[0] ? 0U : 1U;
        if (peers[i] != peer || received_count[i] >= 2) {
            failed = true;
            return;
        }
        if (received_count[i]++ == 0) {
            failed |= std::holds_alternative<Error>(senders[i].feedback(frame));
        } else if (frame.size() == inputs[i].size()) {
            std::ranges::copy(frame, inputs[i].begin());
        } else {
            failed = true;
        }
    }
    void wait(net::Listener &listener, auto ready) {
        const auto deadline = std::chrono::steady_clock::now() + 5s;
        while (!ready()) {
            (void)listener.poll();
            check(!failed && std::chrono::steady_clock::now() < deadline, "pilot exchange failed");
            std::this_thread::sleep_for(1ms);
        }
    }
    void publish(net::Listener &listener, const std::array<pilot::Snapshot, 2> &states) {
        std::array world{rep::Candidate{42, {}}, rep::Candidate{43, {}}, rep::Candidate{44, {}}};
        for (std::size_t i = 0; i < states.size(); ++i)
            for (std::size_t axis = 0; axis < 3; ++axis)
                world[i].position_mm[axis] =
                    static_cast<std::int32_t>(std::lround(states[i].position_metres[axis] * 1000));
        for (std::size_t i = 0; i < peers.size(); ++i) {
            const auto motion = value(pilot::encode(states[i]), "motion");
            const auto frame = value(senders[i].publish(states[i].tick, world), "interest");
            value(listener.send(peers[i], motion), "send motion");
            value(listener.send(peers[i], frame.bytes()), "send interest");
        }
    }
};

void exchange(int fd, Authority &owner, RegionOwner origin) {
    Events events;
    const auto port = free_port();
    auto listener =
        value(net::Listener::open(receive_credentials(fd), port, approved, 2, &events), "listener");
    check(send_value(fd, port), "listener port");
    events.wait(*listener, [&] { return events.peers[0].admission && events.peers[1].admission; });
    const auto states = [&] {
        return std::array{value(owner.grant(events.peers[0]), "first grant"),
                          value(owner.grant(events.peers[1]), "second grant")};
    };
    const auto initial = states();
    Retention retention(fd, owner, {origin.instance});
    check(retention.stage([] { return std::monostate{}; }), "initial retention");
    (void)retention.release();
    events.publish(*listener, initial);
    events.wait(*listener, [&] { return events.received_count == std::array{2U, 2U}; });
    check(retention.stage([&] {
        for (std::size_t i = 0; i < seats.size(); ++i)
            check(!owner.submit(events.peers[i], events.inputs[i]), "input refused");
        const auto updates = value(owner.step(), "shared tick");
        if (origin == original) {
            const security::Action shot{security::Source::projectile, combat::Ship::rival,
                                        security::Spread::chain};
            check(value(owner.act(events.peers[0], initial[0].lease, {2}, shot), "shot") ==
                      security::Verdict::crime,
                  "primary crime");
            (void)value(owner.step(), "pending hit");
        } else {
            const auto crimes = owner.encounter().crimes();
            check(crimes.size() == 2 && crimes[1].when.tick == Tick{4}, "collateral lost");
        }
        return updates;
    }),
          "flight retention");
    const auto updates = std::get<Authority::Updates>(retention.release());
    for (std::size_t i = 0; i < seats.size(); ++i) {
        const auto &receipt = updates[i].receipt;
        if (!receipt)
            throw std::runtime_error("missing receipt");
        value(listener->send(events.peers[i], pilot::encode(*receipt)), "send receipt");
    }
    events.publish(*listener, states());
    events.wait(*listener, [&] { return control_ready(fd); });
    check(receive_value<char>(fd) == 'q', "exchange not complete");
}

void simulate(int fd, bool source) {
    Authority::Migration saved;
    if (source) {
        auto owner = value(Authority::create(seats, {original.instance}, field), "source");
        exchange(fd, *owner, original);
        saved = value(owner->quiesce(transfer), "quiesce");
        check(saved.tick == Tick{3} && send_value(fd, saved), "transfer cut");
    } else {
        check(send_value(fd, 'R'), "prepare");
        saved = receive_value<Authority::Migration>(fd, phase_timeout);
    }
    const auto target = source ? cancelled : moved;
    std::optional<Authority::Recovered> candidate;
    if (!source) {
        candidate = load(saved, {target.instance});
        check(send_value(fd, 'L'), "load");
    }
    const auto grant = receive_value<char>(fd, phase_timeout);
    if (grant == 'q')
        return;
    check(grant == 'a', "missing decision");
    if (source)
        candidate = load(saved, {target.instance});
    exchange(fd, *candidate->owner, target);
}

struct Delivery {
    RegionOwner origin;
    pilot::Receipt receipt;
    pilot::Snapshot motion;
    PublicBytes<rep::max_payload> view;
};

auto receive_view(net::Client &connection) {
    using View = PublicBytes<rep::max_payload>;
    return receive<View>(connection, [](std::span<const unsigned char> bytes) -> Result<View> {
        View frame;
        if (bytes.size() > frame.bytes.size())
            return Error::capacity;
        std::ranges::copy(bytes, frame.bytes.begin());
        frame.size = bytes.size();
        return frame;
    });
}

void pilot_process(int fd, server::Seat controlled) {
    const auto seat = controlled.identity == approved[0] ? 0U : 1U;
    client::RegionRoute route({.region = transfer.region, .vessel = controlled.vessel});
    std::optional<Delivery> delayed;
    for (const bool reconnect : {false, true}) {
        const auto origin = receive_value<RegionOwner>(fd, phase_timeout);
        const auto port = receive_value<std::uint16_t>(fd);
        auto connection = connect_client(receive_credentials(fd), port, origin.server);
        check(send_value(fd, 'j'), "join");
        const auto initial = receive<pilot::Snapshot>(*connection, pilot::decode_snapshot);
        const auto full = receive_view(*connection);
        const auto ack =
            value(route.admit(origin, initial, std::span{full.bytes}.first(full.size), wall),
                  "admission baselines");
        check(initial.lease.version == (reconnect ? 2 - seat : seat + 1) &&
                  route.view().count == 3 &&
                  route.view().items[seat].priority == rep::Priority::controlled,
              "pilot changed seats");
        if (delayed) {
            const auto &old = *delayed;
            check(old.motion.tick == initial.tick &&
                      old.motion.position_metres == initial.position_metres &&
                      !route.current(old.origin) &&
                      std::get<Error>(route.reconcile(old.origin, old.motion)) == Error::stale &&
                      std::get<Error>(route.apply(old.origin, std::span{old.view.bytes}.first(
                                                                  old.view.size))) == Error::stale,
                  "delayed source accepted");
        }
        value(connection->send(rep::encode(ack)), "feedback");
        const auto input = value(route.predict({{seat ? .5F : 1.F}, {}, false}), "new input");
        check(input.lease == initial.lease && input.sequence == 1, "old input survived");
        value(connection->send(value(pilot::encode(input), "input")), "control");
        std::optional<pilot::Input> pending{input};
        const auto deliver = [&](const Delivery &reply) {
            if (pending && route.confirm(reply.origin, reply.receipt, *pending))
                pending.reset();
        };
        const Delivery received{origin, receive<pilot::Receipt>(*connection, pilot::decode_receipt),
                                receive<pilot::Snapshot>(*connection, pilot::decode_snapshot),
                                receive_view(*connection)};
        check(received.receipt == pilot::Receipt{input.tick, 1, pilot::Verdict::applied},
              "wrong receipt");
        if (!reconnect) {
            delayed = received; // Defer the old connection's entire delivery past the decision.
            check(send_value(fd, 'b') && receive_value<char>(fd, phase_timeout) == 'P', "pause");
            route.pause();
            connection.reset();
            check(!route.current(origin) && route.view().count == 3 &&
                      std::get<Error>(route.predict({})) == Error::closed &&
                      std::get<Error>(route.reconcile(origin, delayed->motion)) == Error::stale,
                  "pilot not paused");
            check(send_value(fd, 'P'), "request reconnect");
        } else if (delayed) {
            deliver(*delayed);
            check(pending.has_value(), "source receipt confirmed fresh input");
            deliver(received);
            check(!pending, "fresh receipt ignored");
            const auto correction = value(route.reconcile(origin, received.motion), "fresh motion");
            const auto reply =
                value(route.apply(origin, std::span{received.view.bytes}.first(received.view.size)),
                      "fresh view");
            check(correction.retired == 1 && received.motion.tick == Tick{4} &&
                      received.motion.applied_sequence == 1 && received.view.size < full.size &&
                      reply == rep::Feedback{{4}, rep::Response::applied},
                  "missing fresh delta");
            check(send_value(fd, 'b') && receive_value<char>(fd) == 'q', "finish");
        }
    }
}

void admit(int host, const std::array<int, 2> &pilots, RegionOwner origin, Publication &latest) {
    // One development root per pinned listener. Provision after all forks.
    const std::array subjects{dev::Subject{net::EndpointRole::server, origin.server},
                              dev::Subject{net::EndpointRole::client, approved[0]},
                              dev::Subject{net::EndpointRole::client, approved[1]}};
    const auto issuer = value(dev::Issuer::create(subjects), "issuer");
    const auto root = issuer->root_public_key();
    check(send_value(host, root), "listener root");
    sign_request(*issuer, host, subjects[0], 120s);
    const auto port = receive_value<std::uint16_t>(host);
    for (std::size_t n = 0; n < pilots.size(); ++n) {
        const auto i = origin == original ? n : 1 - n;
        const auto fd = pilots[i];
        check(send_value(fd, origin) && send_value(fd, port) && send_value(fd, root), "route");
        sign_request(*issuer, fd, subjects[i + 1], 120s);
        check(receive_value<char>(fd) == 'j', "pilot join");
    }
    latest = {};
    for (const auto tick : {origin.cut, origin == original ? Tick{3} : Tick{4}}) {
        retain(host, latest, origin.instance, tick);
        check(send_value(host, latest.ticket), "retention receipt");
    }
    for (const auto fd : pilots)
        check(receive_value<char>(fd) == 'b', "delivery");
    check(send_value(host, 'q'), "stop listener");
}
} // namespace

void routing() {
    Child north([](int fd) { simulate(fd, true); });
    Child south([&](int fd) {
        close(north.channel);
        simulate(fd, false);
    });
    const auto client = [&](int fd, server::Seat seat) {
        close(north.channel);
        close(south.channel);
        pilot_process(fd, seat);
    };
    Child first([&](int fd) { client(fd, seats[0]); });
    Child second([&](int fd) {
        close(first.channel);
        client(fd, seats[1]);
    });
    const std::array pilots{first.channel, second.channel};
    check(receive_value<char>(south.channel) == 'R', "no destination");
    Publication latest;
    admit(north.channel, pilots, original, latest);
    const auto cut = receive_value<Authority::Migration>(north.channel);
    publish(cut);
    Authority::Migration saved;
    read_exact(saved.digest);
    read_exact(saved.bytes);
    check(saved.digest == cut.digest && saved.bytes == cut.bytes &&
              send_value(south.channel, saved) && receive_value<char>(south.channel) == 'L',
          "wrong published snapshot");
    report('L');
    check(std::fgetc(stdin) == 'P', "missing pending decision");
    for (const auto fd : pilots)
        check(send_value(fd, 'P') && receive_value<char>(fd) == 'P', "reconnect request");
    report('P');
    const bool move = decision(cut.digest) == 's';
    auto &winner = move ? south : north;
    (move ? north : south).finish();
    check(send_value(winner.channel, 'a'), "authorize");
    admit(winner.channel, pilots, move ? moved : cancelled, latest);
    winner.join(5s);
    first.finish();
    second.finish();
}
} // namespace ngen::test::region
