#include "sdk_consumer/maintenance.hpp"
#include "server/encounter_authority.hpp"

namespace {
using namespace ngen;
using namespace ngen::test::loopback;
using combat::Ship;
using server::EncounterAuthority;
namespace pilot = net::pilot;
constexpr std::array seats{server::Seat{7, 42}, server::Seat{8, 43}};
constexpr std::array approved{seats[0].identity, seats[1].identity};
constexpr Tick cut_tick{2};

struct Events final : net::ListenerEvents {
    struct Pilot {
        net::Peer peer{};
        pilot::Lease lease{};
        std::optional<pilot::Snapshot> joining;
        std::optional<pilot::Receipt> refusal;
        bool ready{};
    };
    std::unique_ptr<EncounterAuthority> owner;
    std::array<Pilot, 2> pilots{};
    bool failed{};

    void joined(net::Peer peer) noexcept override {
        const auto grant = owner->grant(peer);
        if (const auto *state = std::get_if<pilot::Snapshot>(&grant)) {
            auto &pilot = pilots[peer.identity == approved[0] ? 0 : 1];
            pilot.peer = peer;
            pilot.lease = state->lease;
            pilot.joining = *state;
        } else {
            failed = true;
        }
    }
    void left(net::Peer peer) noexcept override {
        owner->revoke(peer);
        failed = true; // Both clients must stay through the exchange.
    }
    void received(net::Peer peer, std::span<const unsigned char> frame) noexcept override {
        auto &pilot = pilots[peer.identity == approved[0] ? 0 : 1];
        pilot.refusal = owner->submit(peer, frame);
        pilot.ready = !pilot.refusal;
    }
};

// Actions are scripted on the owner for the authenticated seats, not a new
// wire command. Direct defense leaves 80 hull for four police penalties.
void resolve(Events &events) {
    auto &owner = *events.owner;
    const auto &game = owner.encounter();
    const auto &victim = events.pilots[1];
    check(game.health().rival.hull == 80 && game.health().bystander.hull == 100 &&
              game.crimes().size() == 1 && game.transfer_hold(Ship::player) == Error::busy,
          "missing primary hit or pending police response");
    check(value(owner.act(victim.peer, victim.lease, {3}, {security::Source::direct, Ship::player}),
                "defense refused") == security::Verdict::defense,
          "restart erased self-defense");
    value(owner.step(), "collateral step failed");
    check(game.crimes().size() == 2 && game.crimes()[1].actor == Ship::player &&
              game.crimes()[1].victim == Ship::bystander && game.crimes()[1].cause == 1 &&
              game.health().bystander.hull == 80 && game.health().player.hull == 80,
          "chain attribution or defense damage changed");
    while (game.boundary().tick < Tick{542})
        value(owner.step(), "police step failed");
    check(game.response(Ship::player) == security::Response{{2}, {302}, {542}} &&
              !game.response(Ship::rival) && !game.alive(Ship::player) &&
              game.health().rival.hull == 80 && game.health().bystander.hull == 80 &&
              game.crimes().size() == 2,
          "damage repeated or police timeline changed");
}

// Run only after closing the listener and joining its service thread. The
// stopped owner keeps the cut, never the disposable storage process alone.
void publish(int directory, const EncounterAuthority::Checkpoint &bytes, int launcher) {
    enum class Fault : std::uint8_t { file_sync, interrupt, lose_ack, none };
    for (const auto fault :
         {Fault::file_sync, Fault::interrupt, Fault::lose_ack, Fault::lose_ack, Fault::none}) {
        check(receive_value<char>(launcher) == 'w', "checkpoint publication refused");
        Child writer([&](int channel) {
            close(launcher);
            char result = 'c';
            try {
                save(directory, bytes, [=](int file) {
                    if ((file != directory && fault == Fault::file_sync) || fsync(file) != 0)
                        return -1;
                    if (file != directory && fault == Fault::interrupt)
                        raise(SIGKILL);
                    return file == directory && fault == Fault::lose_ack ? -1 : 0;
                });
            } catch (const Unpublished &) {
                result = 'p';
            } catch (const Unconfirmed &) {
                result = 'u';
            }
            check(send_value(channel, result), "storage report failed");
        });
        const int status = writer.wait_status(3s);
        char outcome = 'k';
        if (WIFEXITED(status) && WEXITSTATUS(status) == 0)
            outcome = receive_value<char>(writer.channel);
        else
            check(WIFSIGNALED(status) && WTERMSIG(status) == SIGKILL, "checkpoint writer failed");
        if (outcome == 'c')
            return;
        check(send_value(launcher, outcome), "could not request a checkpoint retry");
    }
    throw std::runtime_error("checkpoint publication not confirmed");
}

void host_process(int directory, Endpoint endpoint, bool restart) {
    const auto [fd, port] = endpoint;
    const auto credentials = receive_credentials(fd);
    Events events;
    constexpr std::array wall{physics::Box{.position_metres = {3.0805, 0, 0}, .dynamic = false}};
    const server::EncounterField field{{{{-4.1605, 0, 0}, {}}}, wall};
    constexpr EncounterAuthority::Contacts pressed{true, {false, true}};
    if (restart) {
        const auto digest = receive_value<EncounterAuthority::Digest>(fd);
        events.owner = value(
            EncounterAuthority::restore(seats, {12}, cut_tick, digest,
                                        load<EncounterAuthority::Checkpoint>(directory), field),
            "encounter restore failed");
        check(value(events.owner->contacts(), "restored contacts") == pressed,
              "restart dropped the active contact group");
        const auto &game = events.owner->encounter();
        check(game.boundary().tick == cut_tick && game.crimes().size() == 1 &&
                  game.traces().size() == 1 && game.traces()[0].reserved &&
                  game.health() == combat::Snapshot{},
              "pending chain lost or applied during maintenance");
    } else {
        events.owner =
            value(EncounterAuthority::create(seats, {11}, field), "encounter creation failed");
    }
    auto listener = value(net::Listener::open(credentials, port, approved, 2, &events),
                          "encounter listener failed");
    check(send_value(fd, 'r'), "listener readiness failed");
    const auto end = std::chrono::steady_clock::now() + 6s;
    bool completed = false;
    while (std::chrono::steady_clock::now() < end) {
        (void)listener->poll();
        check(!events.failed, "encounter peer lost");
        for (auto &pilot : events.pilots) {
            if (pilot.joining) {
                const auto frame = value(pilot::encode(*pilot.joining), "join encoding failed");
                value(listener->send(pilot.peer, frame), "join failed");
                pilot.joining.reset();
            }
            if (pilot.refusal) {
                value(listener->send(pilot.peer, pilot::encode(*pilot.refusal)), "refusal failed");
                pilot.refusal.reset();
            }
        }
        if (!completed && events.pilots[0].ready && events.pilots[1].ready) {
            const auto updates = value(events.owner->step(), "joint flight step failed");
            for (std::size_t i = 0; i < updates.size(); ++i) {
                const auto &update = updates[i];
                const auto peer = events.pilots[i].peer;
                if (!update.receipt || !update.snapshot)
                    throw std::runtime_error("missing flight result");
                value(listener->send(peer, pilot::encode(*update.receipt)), "receipt failed");
                const auto frame =
                    value(pilot::encode(*update.snapshot), "snapshot encoding failed");
                value(listener->send(peer, frame), "snapshot failed");
            }
            if (restart) {
                resolve(events);
            } else {
                const auto &actor = events.pilots[0];
                const security::Action shot{security::Source::projectile, Ship::rival,
                                            security::Spread::chain};
                check(value(events.owner->act(actor.peer, actor.lease, cut_tick, shot),
                            "chain refused") == security::Verdict::crime,
                      "missing protected-space crime");
            }
            completed = true;
        }
        if (control_ready(fd)) {
            check(completed && receive_value<char>(fd) == (restart ? 'q' : 'm'),
                  "encounter did not complete");
            if (!restart) {
                check(value(events.owner->contacts(), "source contacts") == pressed,
                      "source did not reach both contacts");
                const auto cut = value(events.owner->stop(), "encounter stop failed");
                listener.reset();
                check(send_value(fd, cut.digest), "could not retain the trusted digest");
                publish(directory, cut.bytes, fd);
            }
            return;
        }
        std::this_thread::sleep_for(2ms);
    }
    throw std::runtime_error("encounter exchange timed out");
}

void fly(Endpoint endpoint, std::size_t seat) {
    const auto [fd, port] = endpoint;
    pilot::Snapshot previous;
    for (const bool restart : {false, true}) {
        auto client = connect_client(receive_credentials(fd), port);
        const auto state = receive<pilot::Snapshot>(*client, pilot::decode_snapshot);
        check(state.lease.vessel == seats[seat].vessel && state.applied_sequence == 0 &&
                  state.lease.version == (restart ? 2 - seat : seat + 1),
              "wrong seat or admission order");
        check(send_value(fd, 'j'), "join confirmation failed");
        const float sign = seat == 0 ? 1.F : -1.F;
        const pilot::Input input{
            state.lease, Tick{state.tick.value + 1}, 1, {seat == 0 ? 1.F : .5F}, {sign}};
        if (restart) {
            check(previous.lease.authority != state.lease.authority && state.tick == cut_tick &&
                      previous.position_metres == state.position_metres &&
                      previous.rotation_xyzw == state.rotation_xyzw &&
                      previous.velocity_mps == state.velocity_mps &&
                      previous.angular_velocity_rps == state.angular_velocity_rps,
                  "restart did not preserve both native motions");
            auto old = input;
            old.lease = previous.lease;
            value(client->send(value(pilot::encode(old), "encode old")), "send old");
            check(receive<pilot::Receipt>(*client, pilot::decode_receipt) ==
                      pilot::Receipt{cut_tick, 1, pilot::Verdict::denied},
                  "old lease accepted");
        }
        value(client->send(value(pilot::encode(input), "encode fresh")), "send fresh");
        check(receive<pilot::Receipt>(*client, pilot::decode_receipt) ==
                  pilot::Receipt{input.tick, 1, pilot::Verdict::applied},
              "new control not applied");
        previous = receive<pilot::Snapshot>(*client, pilot::decode_snapshot);
        check(previous.lease == state.lease && previous.tick == input.tick &&
                  previous.applied_sequence == 1 &&
                  previous.position_metres != state.position_metres &&
                  previous.angular_velocity_rps[0] * sign > 0,
              "wrong pilot motion");
        check(send_value(fd, previous.tick) &&
                  receive_value<char>(fd, 12s) == (restart ? 'q' : 'c'),
              "missing launcher acknowledgement");
    }
}
} // namespace

void encounter_restart(bool maintenance) {
    const auto port = free_port();
    Child host([&](int fd) {
        if (maintenance)
            detach_barrier();
        restart_servers({fd, port}, host_process);
    });
    Child first([&](int fd) {
        close(host.channel);
        if (maintenance)
            detach_barrier();
        fly({fd, port}, 0);
    });
    Child second([&](int fd) {
        close(host.channel);
        close(first.channel);
        if (maintenance)
            detach_barrier();
        fly({fd, port}, 1);
    });
    // Generate the root only after all endpoint launchers have forked.
    constexpr auto client = net::EndpointRole::client;
    constexpr std::array subjects{dev::Subject{net::EndpointRole::server, 4},
                                  dev::Subject{client, approved[0]},
                                  dev::Subject{client, approved[1]}};
    const auto issuer = value(dev::Issuer::create(subjects), "issuer creation failed");
    const auto root = issuer->root_public_key();
    const std::array channels{first.channel, second.channel};
    EncounterAuthority::Digest latest{};
    for (const bool restart : {false, true}) {
        check(send_value(host.channel, root) && (!restart || send_value(host.channel, latest)),
              "host provisioning failed");
        sign_request(*issuer, host.channel, subjects[0], 120s);
        check(receive_value<char>(host.channel) == 'r', "listener not ready");
        for (std::size_t n = 0; n < channels.size(); ++n) {
            const auto i = restart ? 1 - n : n;
            const auto fd = channels[i];
            check((!restart || send_value(fd, 'c')) && send_value(fd, root),
                  "pilot provisioning failed");
            sign_request(*issuer, fd, subjects[i + 1], 120s);
            check(receive_value<char>(fd) == 'j', "pilot not admitted");
        }
        for (const auto fd : channels)
            check(receive_value<Tick>(fd) == (restart ? Tick{3} : cut_tick), "pilot tick mismatch");
        if (!restart) {
            check(send_value(host.channel, 'm'), "maintenance request failed");
            latest = receive_value<EncounterAuthority::Digest>(host.channel);
            if (maintenance)
                barrier("stopped 2");
            // Failed file sync, killed writer, then two lost directory sync replies.
            for (const char expected : {'p', 'k', 'u', 'u'})
                check(send_value(host.channel, 'w') &&
                          receive_value<char>(host.channel) == expected,
                      "source did not retain the cut for a storage retry");
            check(send_value(host.channel, 'w') && receive_value<char>(host.channel) == 'x',
                  "source did not confirm the retained cut and exit");
            if (maintenance)
                barrier("exited");
        }
    }
    host.finish();
    first.finish();
    second.finish();
    if (!maintenance)
        std::puts("Publication retry confirmed; two pilots resumed in reverse order under ship "
                  "and station repulsion; chain 3/4, defense 3, police 302/542");
}
