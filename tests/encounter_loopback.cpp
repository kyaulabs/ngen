#include "encounter_handoff.hpp"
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

enum class SourceExit : std::uint8_t { orderly, before_write, during_retry };

// Inject loss only after the launcher has received the complete cut. Wait for
// channel closure so a fast writer can't overtake the interruption.
void interrupt(const Child &source) {
    check(kill(source.process, SIGKILL) == 0, "source interruption failed");
    pollfd ready{source.channel, POLLIN, 0};
    check(poll(&ready, 1, 3000) == 1 && (static_cast<unsigned>(ready.revents) & POLLHUP),
          "stopped source did not close its channel");
}

// The launcher, not the stopped source, owns all storage attempts.
void publish(int directory, const EncounterAuthority::Checkpoint &bytes, int launcher,
             const Child &source, SourceExit exit) {
    enum class Fault : std::uint8_t { file_sync, kill_writer, lose_ack, none };
    if (exit == SourceExit::before_write)
        interrupt(source);
    bool interrupt_on_retry = exit == SourceExit::during_retry;
    for (const auto fault :
         {Fault::file_sync, Fault::kill_writer, Fault::lose_ack, Fault::lose_ack, Fault::none}) {
        check(receive_value<char>(launcher) == 'w', "checkpoint publication refused");
        Child writer([&](int channel) {
            close(launcher);
            close(source.channel);
            char result = 'c';
            try {
                save(directory, bytes, [=](int file) {
                    if ((file != directory && fault == Fault::file_sync) || fsync(file) != 0)
                        return -1;
                    if (file != directory && fault == Fault::kill_writer)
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
        if (outcome == 'u' && interrupt_on_retry) {
            interrupt(source);
            interrupt_on_retry = false;
        }
        check(send_value(launcher, outcome), "could not request a checkpoint retry");
    }
    throw std::runtime_error("checkpoint publication not confirmed");
}

struct Replacement {
    int directory;
    EncounterAuthority::Digest latest;
    server::AuthorityInstance instance;
};

void host_process(Endpoint endpoint, int channel, const Replacement *restart) {
    const auto [fd, port] = endpoint;
    Events events;
    constexpr std::array wall{physics::Box{.position_metres = {3.0805, 0, 0}, .dynamic = false}};
    const server::EncounterField field{{{{-4.1605, 0, 0}, {}}}, wall};
    constexpr EncounterAuthority::Contacts pressed{true, {false, true}};
    if (restart) {
        events.owner = value(EncounterAuthority::restore(
                                 seats, restart->instance, cut_tick, restart->latest,
                                 load<EncounterAuthority::Checkpoint>(restart->directory), field),
                             "encounter restore failed");
        check(value(events.owner->contacts(), "restored contacts") == pressed,
              "restart dropped the active contact group");
        const auto &game = events.owner->encounter();
        check(game.boundary().tick == cut_tick && game.crimes().size() == 1 &&
                  game.traces().size() == 1 && game.traces()[0].reserved &&
                  game.health() == combat::Snapshot{},
              "pending chain lost or applied during maintenance");
        check(send_value(channel, restart->instance) && receive_value<char>(channel) == 'a',
              "replacement admission not authorized");
    } else {
        events.owner =
            value(EncounterAuthority::create(seats, {11}, field), "encounter creation failed");
    }
    const auto credentials = receive_credentials(fd);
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
                close(fd);
                check(send_value(channel, cut.digest) && send_value(channel, cut.bytes),
                      "checkpoint handoff failed");
                check(receive_value<char>(channel, 12s) == 'x', "publication not confirmed");
            }
            return;
        }
        std::this_thread::sleep_for(2ms);
    }
    throw std::runtime_error("encounter exchange timed out");
}

void restart_encounter(Endpoint endpoint, SourceExit exit) {
    CheckpointStore store;
    {
        Child source([&](int channel) {
            close(store.directory);
            host_process(endpoint, channel, nullptr);
        });
        const auto cut = receive_handoff(source.channel);
        check(send_value(endpoint.channel, cut.digest), "could not retain the trusted digest");
        publish(store.directory, cut.bytes, endpoint.channel, source, exit);
        // Lost acknowledgement is harmless only after verified publication
        // and an observed source exit. Never infer exit from a broken pipe.
        const bool notified = send_value(source.channel, 'x');
        const int status = source.wait_status(3s);
        const bool killed = WIFSIGNALED(status) && WTERMSIG(status) == SIGKILL;
        check(killed || (notified && WIFEXITED(status) && WEXITSTATUS(status) == 0),
              "unexpected source exit");
        check(send_value(endpoint.channel, killed ? 's' : 'x'), "could not report server exit");
    }
    const auto latest = receive_value<EncounterAuthority::Digest>(endpoint.channel);
    // The checkpoint records 11, not previous attempts. Consume each instance
    // even if the process never opened a listener. Allow one pre-admission retry.
    for (const auto instance : {12U, 13U}) {
        const Replacement restart{store.directory, latest, {instance}};
        Child candidate([&](int channel) { host_process(endpoint, channel, &restart); });
        const auto restored = receive_value<server::AuthorityInstance>(candidate.channel);
        check(restored.value == instance && send_value(endpoint.channel, restored),
              "replacement not restored");
        const auto action = receive_value<char>(endpoint.channel);
        if (action == 'k' && instance == 12) {
            check(kill(candidate.process, SIGKILL) == 0, "replacement interruption failed");
            const int status = candidate.wait_status(3s);
            check(WIFSIGNALED(status) && WTERMSIG(status) == SIGKILL,
                  "replacement interruption not confirmed");
            continue;
        }
        // Once released, the candidate may have admitted pilots. Never retry it.
        check(action == 'a' && send_value(candidate.channel, 'a'), "replacement not released");
        candidate.join(8s);
        break;
    }
    store.finish();
}

void fly(Endpoint endpoint, std::size_t seat, bool retry) {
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
            const auto denied = [&](pilot::Lease lease, const char *message) {
                auto old = input;
                old.lease = lease;
                value(client->send(value(pilot::encode(old), "encode old")), "send old");
                check(receive<pilot::Receipt>(*client, pilot::decode_receipt) ==
                          pilot::Receipt{cut_tick, 1, pilot::Verdict::denied},
                      message);
            };
            denied(previous.lease, "old lease accepted");
            if (retry) {
                // The failed instance issued no leases. Even with the correct
                // vessel and admission number, its authority must be unusable.
                auto abandoned = input.lease;
                abandoned.authority = 12;
                denied(abandoned, "abandoned startup instance accepted");
            }
            check(state.lease.authority == (retry ? 13U : 12U), "wrong replacement instance");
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

void rehearse(bool maintenance, SourceExit exit) {
    const auto port = free_port();
    const bool retry = exit == SourceExit::before_write;
    Child host([&](int fd) {
        if (maintenance)
            detach_barrier();
        restart_encounter({fd, port}, exit);
    });
    Child first([&](int fd) {
        close(host.channel);
        if (maintenance)
            detach_barrier();
        fly({fd, port}, 0, retry);
    });
    Child second([&](int fd) {
        close(host.channel);
        close(first.channel);
        if (maintenance)
            detach_barrier();
        fly({fd, port}, 1, retry);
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
        if (restart) {
            check(send_value(host.channel, latest), "could not supply trusted digest");
            check(receive_value<server::AuthorityInstance>(host.channel).value == 12,
                  "first replacement did not restore");
            if (retry) {
                check(send_value(host.channel, 'k') &&
                          receive_value<server::AuthorityInstance>(host.channel).value == 13,
                      "replacement did not retry with a fresh instance");
                if (maintenance)
                    barrier("restored 13");
            }
            check(send_value(host.channel, 'a'), "could not authorize admission");
        }
        check(send_value(host.channel, root), "host provisioning failed");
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
                      "launcher did not retain the cut for a storage retry");
            const char expected_exit = exit == SourceExit::orderly ? 'x' : 's';
            check(send_value(host.channel, 'w') &&
                      receive_value<char>(host.channel) == expected_exit,
                  "launcher did not confirm publication and source exit");
            if (maintenance)
                barrier("exited");
        }
    }
    host.finish();
    first.finish();
    second.finish();
}
} // namespace

void encounter_restart(bool maintenance) {
    if (!maintenance) {
        rehearse(false, SourceExit::orderly);
        rehearse(false, SourceExit::during_retry);
    }
    rehearse(maintenance, SourceExit::before_write);
    if (!maintenance)
        std::puts("Publication retry confirmed after orderly exit and source loss; startup 12 "
                  "killed before admission, 13 resumed both pilots under ship and station "
                  "repulsion; chain 3/4, defense 3, police 302/542");
}
