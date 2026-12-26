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
void defend(Events &events) {
    auto &owner = *events.owner;
    const auto &game = owner.encounter();
    const auto &victim = events.pilots[1];
    check(game.health().rival.hull == 80 && game.health().bystander.hull == 100 &&
              game.crimes().size() == 1 && game.transfer_hold(Ship::player) == Error::busy,
          "missing primary hit or pending police response");
    check(value(owner.act(victim.peer, victim.lease, {3}, {security::Source::direct, Ship::player}),
                "defense refused") == security::Verdict::defense,
          "restart erased self-defense");
}

void check_defense(const security::Encounter &game) {
    check(game.boundary().tick == Tick{3} && game.health().player.hull == 80 &&
              game.health().rival.hull == 80 && game.health().bystander.hull == 100 &&
              game.crimes().size() == 1 && game.traces().size() == 1 &&
              game.traces()[0].primary == Tick{3} && game.traces()[0].secondary == Tick{} &&
              game.traces()[0].reserved && game.response(Ship::player) == security::Response{{2}} &&
              !game.response(Ship::rival),
          "defense or pending collateral changed at the second stop");
}

void resolve(EncounterAuthority &owner) {
    const auto &game = owner.encounter();
    // In the single-stop controls the host, not fresh pilot input, advances tick 4.
    if (game.boundary().tick == Tick{3})
        value(owner.step(), "collateral step failed");
    check(game.boundary().tick == Tick{4} && game.traces().size() == 1 &&
              game.traces()[0].secondary == Tick{4} && !game.traces()[0].reserved &&
              game.crimes().size() == 2 && game.crimes()[1].actor == Ship::player &&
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

struct ExpectedCut {
    Tick tick;
    EncounterAuthority::Digest digest;
};

struct Replacement {
    int directory;
    ExpectedCut latest;
    server::AuthorityInstance instance;
};

void host_process(Endpoint endpoint, int channel, const Replacement *restart) {
    const auto [fd, port] = endpoint;
    Events events;
    constexpr std::array wall{physics::Box{.position_metres = {3.0805, 0, 0}, .dynamic = false}};
    const server::EncounterField field{{{{-4.1605, 0, 0}, {}}}, wall};
    constexpr EncounterAuthority::Contacts pressed{true, {false, true}};
    if (restart) {
        // Report directly to the supervisor before reading a checkpoint. Even a
        // candidate reaped before the launcher forwards readiness is observable.
        check(send_value(fd, restart->instance), "replacement start not reported");
        const auto &[tick, digest] = restart->latest;
        const auto bytes = load<EncounterAuthority::Checkpoint>(restart->directory);
        events.owner =
            value(EncounterAuthority::restore(seats, restart->instance, tick, digest, bytes, field),
                  "encounter restore failed");
        check(value(events.owner->contacts(), "restored contacts") == pressed,
              "restart dropped the active contact group");
        const auto &game = events.owner->encounter();
        if (tick == cut_tick) {
            check(game.boundary().tick == cut_tick && game.crimes().size() == 1 &&
                      game.traces().size() == 1 && game.traces()[0].reserved &&
                      game.health() == combat::Snapshot{},
                  "pending chain lost or applied during maintenance");
        } else {
            check_defense(game);
        }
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
            if (!restart) {
                const auto &actor = events.pilots[0];
                const security::Action shot{security::Source::projectile, Ship::rival,
                                            security::Spread::chain};
                check(value(events.owner->act(actor.peer, actor.lease, cut_tick, shot),
                            "chain refused") == security::Verdict::crime,
                      "missing protected-space crime");
            } else if (restart->latest.tick == cut_tick) {
                defend(events);
                check_defense(events.owner->encounter());
            }
            completed = true;
        }
        if (control_ready(fd)) {
            check(completed, "encounter did not complete");
            const auto action = receive_value<char>(fd);
            if (action == '!' && restart && restart->latest.tick == cut_tick) {
                // The supervisor has both pilots' acknowledgements. No stop or handoff.
                raise(SIGKILL);
                throw std::runtime_error("active server survived interruption");
            }
            if (action == 'q' && restart) {
                resolve(*events.owner);
            } else {
                check(action == 'm' && (!restart || restart->latest.tick == cut_tick),
                      "unexpected maintenance request");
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

[[nodiscard]] bool publish_stop(Child &source, const CheckpointStore &store, Endpoint endpoint,
                                SourceExit exit) {
    // If any handoff bytes arrived, require both exact packets even if the
    // sender has already died. A partial handoff is not the active crash case.
    pollfd ready{source.channel, POLLIN, 0};
    check(poll(&ready, 1, 12000) == 1, "source did not report");
    char byte{};
    const auto count = recv(source.channel, &byte, 1, MSG_PEEK | MSG_DONTWAIT);
    check(count >= 0, "source channel unavailable");
    if (count == 0) {
        const int status = source.wait_status(3s);
        check(WIFSIGNALED(status) && WTERMSIG(status) == SIGKILL, "unexpected loss before stop");
        return false;
    }
    const auto cut = receive_handoff(source.channel);
    check(send_value(endpoint.channel, cut.digest), "could not retain the trusted digest");
    publish(store.directory, cut.bytes, endpoint.channel, source, exit);
    // Never infer exit from a broken pipe, even after publication confirms.
    const bool notified = send_value(source.channel, 'x');
    const int status = source.wait_status(3s);
    const bool killed = WIFSIGNALED(status) && WTERMSIG(status) == SIGKILL;
    check(killed || (notified && WIFEXITED(status) && WEXITSTATUS(status) == 0),
          "unexpected source exit");
    check(send_value(endpoint.channel, killed ? 's' : 'x'), "could not report server exit");
    return true;
}

void restart_encounter(Endpoint endpoint, SourceExit exit) {
    CheckpointStore first;
    std::optional<CheckpointStore> second;
    {
        Child source([&](int channel) {
            close(first.directory);
            host_process(endpoint, channel, nullptr);
        });
        check(publish_stop(source, first, endpoint, exit), "initial checkpoint lost");
    }
    auto *eligible = &first;
    auto latest = receive_value<ExpectedCut>(endpoint.channel);
    // Each attempt consumes an instance, even if it never opened a listener.
    for (const auto instance : {12U, 13U, 14U}) {
        if (!eligible) {
            // Even an intact file and its original trusted digest cannot undo admission.
            const auto bytes = load<EncounterAuthority::Checkpoint>(first.directory);
            EncounterAuthority::Digest digest{};
            check(latest.tick == cut_tick && server::detail::checksum(bytes, digest) &&
                      digest == latest.digest,
                  "expected an intact earlier checkpoint");
            check(send_value(endpoint.channel, server::AuthorityInstance{}),
                  "could not refuse stale restart");
            first.finish();
            return;
        }
        auto &store = *eligible;
        const Replacement restart{store.directory, latest, {instance}};
        Child candidate([&](int channel) { host_process(endpoint, channel, &restart); });
        const auto restored = receive_value<server::AuthorityInstance>(candidate.channel);
        check(restored.value == instance && send_value(endpoint.channel, 'v'),
              "replacement not restored");
        const auto action = receive_value<char>(endpoint.channel);
        if (action == 'k' && instance == 12) {
            check(kill(candidate.process, SIGKILL) == 0, "replacement interruption failed");
            const int status = candidate.wait_status(3s);
            check(WIFSIGNALED(status) && WTERMSIG(status) == SIGKILL,
                  "replacement interruption not confirmed");
            continue;
        }
        // Consume permission before the listener can open, not on the first pilot report.
        eligible = nullptr;
        check(action == 'a' && send_value(candidate.channel, 'a'), "replacement not released");
        if (instance == 13) {
            auto &next = second.emplace();
            if (publish_stop(candidate, next, endpoint, SourceExit::orderly)) {
                store.finish();
                eligible = &next;
            } else {
                check(send_value(endpoint.channel, '!'), "could not report active server loss");
            }
            latest = receive_value<ExpectedCut>(endpoint.channel);
            continue;
        }
        candidate.join(8s);
        store.finish();
        return;
    }
}

void fly(Endpoint endpoint, std::size_t seat, bool retry, unsigned last) {
    const auto [fd, port] = endpoint;
    pilot::Snapshot previous;
    pilot::Lease original;
    for (unsigned target = 2; target <= last; ++target) {
        const bool restart = target > 2;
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
            check(previous.lease.authority != state.lease.authority &&
                      state.tick == previous.tick &&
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
                          pilot::Receipt{state.tick, 1, pilot::Verdict::denied},
                      message);
            };
            denied(previous.lease, "old lease accepted");
            if (target == 4)
                denied(original, "first lease revived after second stop");
            if (retry) {
                // The failed instance issued no leases. Even with the correct
                // vessel and admission number, its authority must be unusable.
                auto abandoned = input.lease;
                abandoned.authority = 12;
                denied(abandoned, "abandoned startup instance accepted");
            }
            const auto resumed = target == 3 ? 13U : 14U;
            check(state.lease.authority == (retry ? resumed : 12U), "wrong replacement instance");
        } else {
            original = state.lease;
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
                  receive_value<char>(fd, 12s) == (target == last ? 'q' : 'c'),
              "missing launcher acknowledgement");
    }
}

void rehearse(bool maintenance, SourceExit exit, bool crash = false) {
    const auto port = free_port();
    const bool retry = exit == SourceExit::before_write;
    const auto last = retry && !crash ? 4U : 3U;
    Child host([&](int fd) {
        if (maintenance)
            detach_barrier();
        restart_encounter({fd, port}, exit);
    });
    Child first([&](int fd) {
        close(host.channel);
        if (maintenance)
            detach_barrier();
        fly({fd, port}, 0, retry, last);
    });
    Child second([&](int fd) {
        close(host.channel);
        close(first.channel);
        if (maintenance)
            detach_barrier();
        fly({fd, port}, 1, retry, last);
    });
    // Generate the root only after all endpoint launchers have forked.
    constexpr auto client = net::EndpointRole::client;
    constexpr std::array subjects{dev::Subject{net::EndpointRole::server, 4},
                                  dev::Subject{client, approved[0]},
                                  dev::Subject{client, approved[1]}};
    const auto issuer = value(dev::Issuer::create(subjects), "issuer creation failed");
    const auto root = issuer->root_public_key();
    const std::array channels{first.channel, second.channel};
    ExpectedCut latest{};
    for (unsigned target = 2; target <= last; ++target) {
        const bool restart = target > 2;
        if (restart) {
            check(send_value(host.channel, latest), "could not supply trusted digest");
            const auto expect_restore = [&](unsigned expected) {
                check(receive_value<server::AuthorityInstance>(host.channel).value == expected,
                      "wrong replacement started");
                check(receive_value<char>(host.channel) == 'v', "replacement not verified");
            };
            expect_restore(target == 3 ? 12U : 14U);
            if (retry && target == 3) {
                check(send_value(host.channel, 'k'), "could not request startup interruption");
                expect_restore(13);
            }
            if (maintenance)
                barrier(target == 3 ? "restored 13" : "restored 14");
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
            check(receive_value<Tick>(fd) == Tick{target}, "pilot tick mismatch");
        if (target != last) {
            check(send_value(host.channel, 'm'), "maintenance request failed");
            const auto digest = receive_value<EncounterAuthority::Digest>(host.channel);
            check(!restart || digest != latest.digest,
                  "second stop reused the previous checkpoint");
            latest = {Tick{target}, digest};
            if (maintenance)
                barrier(restart ? "stopped 3" : "stopped 2");
            // Failed file sync, killed writer, then two lost directory sync replies.
            for (const char expected : {'p', 'k', 'u', 'u'})
                check(send_value(host.channel, 'w') &&
                          receive_value<char>(host.channel) == expected,
                      "launcher did not retain the cut for a storage retry");
            const char expected_exit = restart || exit == SourceExit::orderly ? 'x' : 's';
            check(send_value(host.channel, 'w') &&
                      receive_value<char>(host.channel) == expected_exit,
                  "launcher did not confirm publication and source exit");
            if (maintenance)
                barrier(restart ? "exited 3" : "exited");
        }
    }
    if (crash) {
        check(send_value(host.channel, '!') && receive_value<char>(host.channel) == '!',
              "launcher did not confirm loss after admission");
        // Offer the very same trusted tick-2 checkpoint that worked before admission.
        check(send_value(host.channel, latest) &&
                  receive_value<server::AuthorityInstance>(host.channel).value == 0,
              "launcher restored a consumed checkpoint after flight");
        host.join(5s);
        char extra{};
        check(recv(host.channel, &extra, 1, MSG_DONTWAIT) == 0,
              "unexpected replacement after refusal");
    } else {
        host.finish();
    }
    first.finish();
    second.finish();
}
} // namespace

void encounter_restart(bool maintenance) {
    if (!maintenance) {
        rehearse(false, SourceExit::orderly);
        rehearse(false, SourceExit::during_retry);
        rehearse(false, SourceExit::before_write, /*crash=*/true);
    }
    rehearse(maintenance, SourceExit::before_write);
    if (!maintenance)
        std::puts("Publication retry confirmed after orderly exit and source loss; startup 12 "
                  "killed before admission, 13 and 14 resumed both pilots at ticks 2 and 3 under "
                  "ship and station repulsion; chain 3/4, defense 3, police 302/542; "
                  "tick-2 rollback refused after active server loss at tick 3");
}
