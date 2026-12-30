#include "client/region_route.hpp"
#include "encounter_retention.hpp"
#include "net/protocol/pilot_bytes.hpp"
#include "region_boundary.hpp"
#include "region_probe.hpp"
#include <cmath>
#include <steam/isteamnetworkingutils.h>

namespace ngen::test::region {
namespace {
using namespace loopback;
using client::RegionOwner;
namespace pilot = net::pilot;
namespace rep = net::replication;
constexpr std::array approved{seats[0].identity, seats[1].identity};
struct Plan {
    Authority::Transfer key{transfer};
    unsigned char source{'n'};
    enum Mode : unsigned char { normal, partition, unavailable, dense, cut_loss } mode{};
    RegionOwner original() const {
        return {key.region, key.epoch, source == 'n' ? 4U : 5U, 11 + 4 * (key.epoch - 1), {1}};
    }
    RegionOwner target(bool move) const {
        const auto from = original();
        return {key.region,
                key.epoch + 1,
                move ? 9 - from.server : from.server,
                from.instance + (move ? 1U : 2U),
                {3}};
    }
};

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

struct Impact {
    std::size_t cause{};
    unsigned rival{}, bystander{};
};

void exchange(int fd, Authority &owner, RegionOwner origin, bool partition = false) {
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
    // GNS test knobs are process-global. This isolated receiver owns one listener.
    const auto loss = [](float percent) {
        auto &utils = *SteamNetworkingUtils();
        check(utils.SetGlobalConfigValueFloat(k_ESteamNetworkingConfig_FakePacketLoss_Send,
                                              percent) &&
                  utils.SetGlobalConfigValueFloat(k_ESteamNetworkingConfig_FakePacketLoss_Recv,
                                                  percent),
              "cannot configure loopback partition");
    };
    if (partition)
        loss(100.F);
    events.publish(*listener, initial);
    if (partition) {
        const auto end = std::chrono::steady_clock::now() + 60ms;
        do {
            (void)listener->poll();
            check(!events.failed && events.received_count == std::array{0U, 0U},
                  "baselines acknowledged during partition");
            std::this_thread::sleep_for(1ms);
        } while (std::chrono::steady_clock::now() < end);
        loss(0.F);
    }
    events.wait(*listener, [&] { return events.received_count == std::array{2U, 2U}; });
    check(retention.stage([&] {
        for (std::size_t i = 0; i < seats.size(); ++i)
            check(!owner.submit(events.peers[i], events.inputs[i]), "input refused");
        const auto updates = value(owner.step(), "shared tick");
        if (origin.cut == Tick{1}) {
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
    if (origin.cut == Tick{3}) {
        const auto &game = owner.encounter();
        const auto health = game.health();
        check(send_value(fd,
                         Impact{game.crimes()[1].cause, health.rival.hull, health.bystander.hull}),
              "combat report");
    }
}

void simulate(int fd, const Plan &plan, bool source) {
    Authority::Migration saved;
    std::future<Boundary> busy;
    if (source) {
        auto owner = value(Authority::create(seats, {plan.original().instance}, field), "source");
        exchange(fd, *owner, plan.original());
        saved = value(owner->quiesce(plan.key), "quiesce");
        check(saved.tick == Tick{3} && send_value(fd, saved), "transfer cut");
    } else {
        if (plan.mode == Plan::dense) {
            std::promise<void> ready;
            auto started = ready.get_future();
            busy = std::async(std::launch::async, dense_boundary, std::move(ready));
            started.get();
        }
        check(send_value(fd, 'R'), "prepare");
        saved = receive_value<Authority::Migration>(fd, phase_timeout);
    }
    const auto target = plan.target(!source);
    std::optional<Authority::Recovered> candidate;
    if (!source) {
        candidate = load(saved, {target.instance}, plan.key);
        check(send_value(fd, 'L'), "load");
    }
    auto grant = receive_value<char>(fd, phase_timeout);
    if (source && grant == 'C') {
        check(send_value(fd, plan.key.epoch), "delayed writer");
        grant = receive_value<char>(fd, phase_timeout);
    }
    if (grant == 'q')
        return;
    check(grant == 'a', "missing decision");
    if (source)
        candidate = load(saved, {target.instance}, plan.key);
    exchange(fd, *candidate->owner, target, plan.mode == Plan::partition);
    if (busy.valid())
        check(send_value(fd, busy.get()), "fleet results");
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

struct Frames {
    unsigned count{};
    long long gap{}, first{};
};

void pilot_process(int fd, server::Seat controlled) {
    const auto seat = controlled.identity == approved[0] ? 0U : 1U;
    client::RegionRoute route({.region = transfer.region, .vessel = controlled.vessel});
    std::optional<Delivery> delayed;
    Frames frames;
    std::jthread presentation;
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
            // Headless presentation owns an immutable copy, never the live pilot route.
            presentation = std::jthread([view = route.view(), seat, controlled, &frames,
                                         start = now_ns()](const std::stop_token &stop) {
                auto previous = start;
                while (!stop.stop_requested()) {
                    const auto now = now_ns();
                    if (view.count != 3 || view.items[seat].id != controlled.vessel ||
                        view.items[seat].priority != rep::Priority::controlled) {
                        frames.count = 0;
                        return;
                    }
                    if (!frames.count)
                        frames.first = now;
                    ++frames.count;
                    frames.gap = std::max(frames.gap, now - previous);
                    previous = now;
                    std::this_thread::sleep_for(16667us);
                }
                frames.gap = std::max(frames.gap, now_ns() - previous);
            });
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
            check(send_value(fd, 'b'), "delivery");
            presentation.request_stop();
            presentation.join();
            check(frames.count && send_value(fd, frames) && receive_value<char>(fd) == 'q',
                  "finish");
        }
    }
}

struct Timing {
    long long retained{}, delivered{};
    Impact hit;
};
Timing admit(int host, const std::array<int, 2> &pilots, RegionOwner origin, Publication &latest) {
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
        const auto i = origin.cut == Tick{1} ? n : 1 - n;
        const auto fd = pilots[i];
        check(send_value(fd, origin) && send_value(fd, port) && send_value(fd, root), "route");
        sign_request(*issuer, fd, subjects[i + 1], 120s);
        check(receive_value<char>(fd) == 'j', "pilot join");
    }
    Timing times;
    latest = {};
    for (const auto tick : {origin.cut, origin.cut == Tick{1} ? Tick{3} : Tick{4}}) {
        retain(host, latest, origin.instance, tick);
        times.retained = now_ns();
        check(send_value(host, latest.ticket), "retention receipt");
    }
    for (const auto fd : pilots)
        check(receive_value<char>(fd) == 'b', "delivery");
    times.delivered = now_ns();
    check(send_value(host, 'q'), "stop listener");
    if (origin.cut == Tick{3}) {
        times.hit = receive_value<Impact>(host);
        check(times.hit.cause == 1 && times.hit.rival == 80 && times.hit.bystander == 80,
              "wrong resumed damage or cause");
    }
    return times;
}

void interrupt(Child &child) {
    check(child.process > 0 && kill(child.process, SIGKILL) == 0, "interruption");
    const auto status = child.wait_status(5s);
    check(WIFSIGNALED(status) && WTERMSIG(status) == SIGKILL, "server not killed");
}
} // namespace

void routing(bool trial) {
    Plan plan;
    if (trial) {
        std::array<unsigned char, 10> header{};
        read_exact(header);
        pilot::detail::Reader in(header);
        plan.source = in.byte();
        const auto epoch = in.read<std::uint64_t>();
        check((plan.source == 'n' || plan.source == 's') && epoch && epoch <= 20000, "bad trial");
        plan.key = {7, epoch, 80 + epoch};
        plan.mode = static_cast<Plan::Mode>(in.byte());
        check(plan.mode <= Plan::cut_loss, "bad mode");
    }
    Child source([&](int fd) { simulate(fd, plan, true); });
    Child destination([&](int fd) {
        close(source.channel);
        simulate(fd, plan, false);
    });
    const auto client = [&](int fd, server::Seat seat) {
        close(source.channel);
        close(destination.channel);
        pilot_process(fd, seat);
    };
    Child first([&](int fd) { client(fd, seats[0]); });
    Child second([&](int fd) {
        close(first.channel);
        client(fd, seats[1]);
    });
    const std::array pilots{first.channel, second.channel};
    check(receive_value<char>(destination.channel, phase_timeout) == 'R', "no destination");
    Publication latest;
    const auto before = admit(source.channel, pilots, plan.original(), latest);
    const auto cut = receive_value<Authority::Migration>(source.channel);
    if (plan.mode == Plan::cut_loss)
        interrupt(source);
    publish(cut);
    Authority::Migration saved;
    read_exact(saved.digest);
    read_exact(saved.bytes);
    check(saved.digest == cut.digest && saved.bytes == cut.bytes, "wrong published snapshot");
    if (plan.mode == Plan::unavailable) {
        interrupt(destination);
        report('U');
    } else {
        check(send_value(destination.channel, saved) &&
                  receive_value<char>(destination.channel) == 'L',
              "destination did not load");
        report('L');
    }
    check(std::fgetc(stdin) == 'P', "missing pending decision");
    for (const auto fd : pilots)
        check(send_value(fd, 'P') && receive_value<char>(fd) == 'P', "reconnect request");
    report('P');
    bool restart = false;
    if (trial) {
        while (true) {
            const int command = std::fgetc(stdin);
            if (command == '.' || command == 'R') {
                restart = command == 'R';
                if (restart) {
                    read_exact(saved.bytes);
                    check(saved.bytes == cut.bytes, "replacement snapshot mismatch");
                }
                break;
            }
            if (command == 'S') {
                int status{};
                check(source.process > 0 && kill(source.process, SIGSTOP) == 0 &&
                          waitpid(source.process, &status, WUNTRACED) == source.process &&
                          WIFSTOPPED(status) && WSTOPSIG(status) == SIGSTOP,
                      "source not stopped");
                report('S');
                continue;
            }
            if (command == 'C') {
                check(source.process > 0 && kill(source.process, SIGCONT) == 0 &&
                          send_value(source.channel, 'C') &&
                          receive_value<std::uint64_t>(source.channel) == plan.key.epoch,
                      "paused writer changed epoch");
                report('C');
                continue;
            }
            check(command == 'K' || command == 'D', "unknown interruption");
            interrupt(command == 'K' ? source : destination);
            report(static_cast<char>(command));
        }
    }
    // A complete grant is actionable without EOF or advance notice of retries.
    const auto writer = decision(cut.digest, plan.key.epoch, true);
    const bool move = writer != plan.source;
    auto &winner = move ? destination : source;
    auto &loser = move ? source : destination;
    if (loser.process > 0)
        loser.finish();
    check(restart == (winner.process == -1), "incorrect restart decision");
    auto target = plan.target(move);
    Timing after;
    std::optional<Boundary> fleet;
    if (restart) {
        target.instance = plan.original().instance + 3;
        Child replacement([&](int fd) {
            for (const int inherited :
                 {source.channel, destination.channel, first.channel, second.channel})
                close(inherited);
            auto loaded = load(saved, {target.instance}, plan.key);
            exchange(fd, *loaded.owner, target);
        });
        after = admit(replacement.channel, pilots, target, latest);
        replacement.join(5s);
    } else {
        check(send_value(winner.channel, 'a'), "authorize");
        after = admit(winner.channel, pilots, target, latest);
        if (plan.mode == Plan::dense)
            fleet = receive_value<Boundary>(winner.channel, phase_timeout);
        winner.join(5s);
    }
    check(latest.ticket.tick == Tick{4} && latest.ticket.serial == 2, "wrong completion");
    if (trial)
        report('A');
    // Only acknowledge matching replays of the completed grant. This loop
    // cannot create a new server or release either pilot for a second tick.
    for (int next = std::fgetc(stdin); next != EOF; next = std::fgetc(stdin)) {
        check(std::ungetc(next, stdin) != EOF &&
                  decision(cut.digest, plan.key.epoch, true) == writer,
              "conflicting completed grant");
        report('=');
    }
    const auto a = receive_value<Frames>(first.channel);
    const auto b = receive_value<Frames>(second.channel);
    first.finish();
    second.finish();
    std::puts("resumed 4");
    if (trial)
        std::printf("%lld %lld %lld %u %lld %u %lld %zu %u %u %lld %lld\n", before.retained,
                    after.retained, after.delivered, a.count, a.gap, b.count, b.gap,
                    after.hit.cause, after.hit.rival, after.hit.bystander, a.first, b.first);
    if (fleet) {
        for (const auto &step : fleet->steps) {
            const auto &t = step.totals;
            std::printf("%lu %lld %lld %lld %lu %lu %lu %lu %lu\n", t.steps, step.start, step.end,
                        step.deadline, t.sweeps, t.hits, t.misses, t.views, fleet->resolved);
        }
    }
}
} // namespace ngen::test::region
