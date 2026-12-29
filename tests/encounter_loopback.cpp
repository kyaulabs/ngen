#include "encounter_handoff.hpp"
#include "encounter_retention.hpp"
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
constexpr std::array wall{physics::Box{.position_metres = {3.0805, 0, 0}, .dynamic = false}};
constexpr server::EncounterField field{{{{-4.1605, 0, 0}, {}}}, wall};
constexpr EncounterAuthority::Contacts pressed{true, {false, true}};
constexpr security::Action shot{security::Source::projectile, Ship::rival, security::Spread::chain};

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
    void poll(net::Listener &listener) {
        (void)listener.poll();
        check(!failed, "encounter peer lost");
        for (auto &pilot : pilots) {
            if (pilot.joining) {
                const auto frame = value(pilot::encode(*pilot.joining), "join encoding failed");
                value(listener.send(pilot.peer, frame), "join failed");
                pilot.joining.reset();
            }
            if (pilot.refusal) {
                value(listener.send(pilot.peer, pilot::encode(*pilot.refusal)), "refusal failed");
                pilot.refusal.reset();
            }
        }
    }
};

// Actions are scripted on the owner for the authenticated seats, not a new
// wire command. Direct defense leaves 80 hull for four police penalties.
security::Verdict defend(Events &events) {
    auto &owner = *events.owner;
    const auto &game = owner.encounter();
    const auto &victim = events.pilots[1];
    check(game.health().rival.hull == 80 && game.health().bystander.hull == 100 &&
              game.crimes().size() == 1 && game.transfer_hold(Ship::player) == Error::busy,
          "missing primary hit or pending police response");
    const auto result =
        value(owner.act(victim.peer, victim.lease, {3}, {security::Source::direct, Ship::player}),
              "defense refused");
    check(result == security::Verdict::defense, "restart erased self-defense");
    return result;
}

void check_defense(const security::Encounter &game) {
    check(game.boundary().tick == Tick{3} && game.health().player.hull == 80 &&
              game.health().rival.hull == 80 && game.health().bystander.hull == 100 &&
              game.crimes().size() == 1 && game.traces().size() == 1 &&
              game.traces()[0].primary == Tick{3} && game.traces()[0].secondary == Tick{} &&
              game.traces()[0].reserved && game.response(Ship::player) == security::Response{{2}} &&
              !game.response(Ship::rival),
          "wrong defense or pending collateral at tick 3");
}

void check_collateral(const security::Encounter &game, bool defended = true) {
    check(game.boundary().tick == Tick{4} && game.traces().size() == 1 &&
              game.traces()[0].secondary == Tick{4} && !game.traces()[0].reserved &&
              game.crimes().size() == 2 && game.crimes()[1].actor == Ship::player &&
              game.crimes()[1].victim == Ship::bystander && game.crimes()[1].cause == 1 &&
              game.health().bystander.hull == 80 && game.health().rival.hull == 80 &&
              game.health().player.hull == (defended ? 80 : 100),
          "chain attribution or defense damage changed");
}

void resolve_police(EncounterAuthority &owner, Tick resolved = {542}) {
    const auto &game = owner.encounter();
    while (game.boundary().tick < resolved)
        value(owner.step(), "police step failed");
    check(game.response(Ship::player) == security::Response{{2}, {302}, resolved} &&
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
        events.poll(*listener);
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
                // Single-stop controls have no fresh pilot input for tick 4.
                if (events.owner->encounter().boundary().tick == Tick{3})
                    value(events.owner->step(), "collateral step failed");
                check_collateral(events.owner->encounter());
                resolve_police(*events.owner);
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

pilot::Input drive(pilot::Lease lease, std::size_t seat, Tick tick, std::uint64_t sequence) {
    return {lease, tick, sequence, {seat == 0 ? 1.F : .5F}, {seat == 0 ? 1.F : -1.F}};
}

bool same_motion(const pilot::Snapshot &a, const pilot::Snapshot &b) {
    return a.tick == b.tick && a.position_metres == b.position_metres &&
           a.rotation_xyzw == b.rotation_xyzw && a.velocity_mps == b.velocity_mps &&
           a.angular_velocity_rps == b.angular_velocity_rps;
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
        const auto input = drive(state.lease, seat, {state.tick.value + 1}, 1);
        if (restart) {
            check(previous.lease.authority != state.lease.authority && same_motion(previous, state),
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

constexpr std::array subjects{dev::Subject{net::EndpointRole::server, 4},
                              dev::Subject{net::EndpointRole::client, approved[0]},
                              dev::Subject{net::EndpointRole::client, approved[1]}};

void admit(const dev::Issuer &issuer, int host, const std::array<int, 2> &channels, bool restart) {
    const auto root = issuer.root_public_key();
    check(send_value(host, root), "host provisioning failed");
    sign_request(issuer, host, subjects[0], 120s);
    check(receive_value<char>(host) == 'r', "listener not ready");
    for (std::size_t n = 0; n < channels.size(); ++n) {
        const auto i = restart ? 1 - n : n;
        const auto fd = channels[i];
        check((!restart || send_value(fd, 'c')) && send_value(fd, root),
              "pilot provisioning failed");
        sign_request(issuer, fd, subjects[i + 1], 120s);
        check(receive_value<char>(fd) == 'j', "pilot not admitted");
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
    const auto issuer = value(dev::Issuer::create(subjects), "issuer creation failed");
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
        admit(*issuer, host.channel, channels, restart);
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

using Clock = std::chrono::steady_clock;
using Micros = std::chrono::microseconds;
using PilotPair = std::array<pilot::Snapshot, 2>;
struct RecoveredMotion {
    PilotPair joined;
    PilotPair delivered;
};

// Independent physics control, never a source of restored state. Combat changes
// no flight body in this interval. Drive through the first new step, then coast.
void compare_path(Events &events, const RecoveredMotion &recovered) {
    const auto &[joined, delivered] = recovered;
    auto control = value(EncounterAuthority::create(seats, {1}, field), "control creation failed");
    const auto resumed = joined.front().tick.value;
    for (std::uint64_t tick = 2; tick <= resumed + 120; ++tick) {
        if (tick <= resumed + 1) {
            for (std::size_t i = 0; i < seats.size(); ++i) {
                const auto peer = events.pilots[i].peer;
                const auto lease = value(control->grant(peer), "control grant").lease;
                const auto input = drive(lease, i, {tick}, tick - 1);
                check(!control->submit(peer, value(pilot::encode(input), "control encoding")),
                      "control thrust refused");
            }
        } else {
            value(events.owner->step(), "recovered coast failed");
        }
        const auto expected = value(control->step(), "control step failed");
        if (tick < resumed)
            continue;
        const auto contacts =
            tick == resumed ? pressed : value(events.owner->contacts(), "contacts lost");
        check(contacts == value(control->contacts(), "control contacts"), "contact group diverged");
        for (std::size_t i = 0; i < seats.size(); ++i) {
            const auto actual = tick == resumed ? joined[i]
                                                : value(events.owner->grant(events.pilots[i].peer),
                                                        "missing recovered motion");
            const auto &motion = expected[i].snapshot;
            if (!motion || !same_motion(*motion, actual))
                throw std::runtime_error("motion diverged from uninterrupted flight");
            if (tick == resumed + 1)
                check(same_motion(actual, delivered[i]), "pilot received stale motion");
        }
    }
}

// A report follows each successful tick-3 or tick-4 send. The launcher
// chooses when to interrupt. No signal or client response authorizes a send.
enum class Frame : unsigned char { receipt, snapshot, defense };
struct Sent {
    Frame frame;
    std::size_t seat;
    Micros delay;
};

enum class Loss : std::uint8_t {
    before,
    receipt,
    first,
    both,
    pending,
    defense,
    queued_retry,
    queued_hold
};

bool defense_queued(Loss loss) { return loss == Loss::queued_retry || loss == Loss::queued_hold; }

void live_server(Endpoint endpoint, int channel, Loss loss, const Publication *restart = nullptr) {
    const auto [fd, port] = endpoint;
    Events events;
    const server::AuthorityInstance instance{restart ? restart->ticket.source + 1 : 11U};
    if (restart) {
        check(send_value(fd, instance), "replacement start not reported");
        const auto &key = restart->ticket;
        events.owner = value(EncounterAuthority::restore(seats, instance, key.tick, key.digest,
                                                         restart->bytes, field),
                             "live restore failed");
        check(value(events.owner->contacts(), "restored contacts") == pressed,
              "active repulsion lost");
        const auto &game = events.owner->encounter();
        if (key.tick == Tick{4})
            check_collateral(game);
        else if (key.serial == 5)
            check_defense(game);
        else
            check(game.boundary().tick == Tick{3} && game.health().player.hull == 100 &&
                      game.health().rival.hull == 80 && game.health().bystander.hull == 100 &&
                      game.crimes().size() == 1 && game.traces().size() == 1 &&
                      game.traces()[0].reserved,
                  "wrong flight cut before defense");
    } else {
        events.owner =
            value(EncounterAuthority::create(seats, instance, field), "live creation failed");
    }
    Retention queue(channel, *events.owner, instance);
    check(queue.stage([] { return std::monostate{}; }) &&
              std::holds_alternative<std::monostate>(queue.release()),
          "unprotected join");
    if (restart)
        check(send_value(fd, 'v') && receive_value<char>(fd, 2 * phase_timeout) == 'a',
              "recovery admission not authorized");
    auto listener = value(net::Listener::open(receive_credentials(fd), port, approved, 2, &events),
                          "live listener failed");
    check(send_value(fd, 'r'), "live listener readiness");
    const auto send_result = [&](Frame frame, std::size_t seat,
                                 std::span<const unsigned char> bytes, Tick tick,
                                 Clock::time_point start) {
        value(listener->send(events.pilots[seat].peer, bytes), "live result send failed");
        if (tick != Tick{3} && tick != Tick{4})
            return;
        const auto delay = std::chrono::duration_cast<Micros>(Clock::now() - start);
        check(send_value(channel, Sent{frame, seat, delay}), "send report failed");
        if (!restart)
            check(receive_value<char>(channel, phase_timeout) == 'n', "send barrier failed");
    };
    const auto confirm_defense = [&] {
        Clock::time_point completed;
        check(queue.stage([&] {
            const auto verdict = defend(events);
            completed = Clock::now();
            return verdict;
        }),
              "defense queue full");
        const auto verdict = std::get<security::Verdict>(queue.release());
        check_defense(events.owner->encounter());
        // Fixture-only result on the authenticated connection, not an SDK message.
        const std::array marker{static_cast<unsigned char>(verdict)};
        send_result(Frame::defense, 1, marker, {3}, completed);
    };
    PilotPair joined{};
    const auto first = restart ? restart->ticket.tick.value + 1 : 2U;
    for (auto tick = first; tick <= (restart ? first : 3U); ++tick) {
        const auto end = Clock::now() + 6s;
        while (!events.pilots[0].ready || !events.pilots[1].ready) {
            check(Clock::now() < end, "joint control timed out");
            events.poll(*listener);
            std::this_thread::sleep_for(2ms);
        }
        if (restart) {
            for (std::size_t i = 0; i < joined.size(); ++i)
                joined[i] = value(events.owner->grant(events.pilots[i].peer), "missing rejoin");
        }
        // This is a fresh scripted action by the rejoined rival, not replay.
        if (restart && restart->ticket.serial == 4 && loss != Loss::queued_hold)
            confirm_defense();
        Clock::time_point completed;
        check(queue.stage([&] {
            auto result = value(events.owner->step(), "live flight failed");
            completed = Clock::now();
            return result;
        }),
              "flight queue full");
        if (tick == 2) {
            // Stage the attack without waiting for the flight reply. Only the
            // first record is on the socket until its exact acknowledgement.
            const auto &actor = events.pilots[0];
            check(queue.stage([&] {
                return value(events.owner->act(actor.peer, actor.lease, cut_tick, shot),
                             "chain refused");
            }),
                  "shot queue full");
        } else if (tick == 3) {
            check(send_value(channel, events.owner->encounter().boundary().tick),
                  "queued flight not reported");
            check(std::get<security::Verdict>(queue.release()) == security::Verdict::crime,
                  "unprotected attack");
            if (defense_queued(loss)) {
                // Flight is in transit. The later defense must fit locally, but
                // the next step must not run while both slots are occupied.
                check(queue.stage([&] { return defend(events); }), "defense did not fit");
                check(!queue.stage([&] { return value(events.owner->step(), "extra step"); }),
                      "flight advanced past pending defense");
                check_defense(events.owner->encounter());
                check(send_value(channel, 'd'), "queued defense not reported");
            }
        }
        const auto updates = std::get<EncounterAuthority::Updates>(queue.release());
        if (tick == 4)
            check_collateral(events.owner->encounter(), loss != Loss::queued_hold);
        for (std::size_t i = 0; i < updates.size(); ++i) {
            const auto &result = updates[i];
            auto &pilot = events.pilots[i];
            if (!result.receipt || !result.snapshot)
                throw std::runtime_error("missing live pilot result");
            send_result(Frame::receipt, i, pilot::encode(*result.receipt), {tick}, completed);
            send_result(Frame::snapshot, i, value(pilot::encode(*result.snapshot), "encode"),
                        {tick}, completed);
            pilot.ready = false;
        }
    }
    if (!restart)
        confirm_defense();
    check(restart && receive_value<char>(channel, phase_timeout) == 'q', "unplanned server exit");
    // The launcher has consumed 'q'. Read the pilots' decoded results from
    // the supervisor only after flight has finished, never during restore.
    compare_path(events, {.joined = joined, .delivered = receive_value<PilotPair>(fd)});
    resolve_police(*events.owner, loss == Loss::queued_hold ? Tick{602} : Tick{542});
}

struct Observation {
    Ticket flight{}, latest{};
    std::array<Sent, 5> sends{};
    std::size_t count{};

    void record(int channel) { sends.at(count++) = receive_value<Sent>(channel); }
};

void check_flight_sends(std::span<const Sent> sends) {
    for (std::size_t i = 0; i < sends.size(); ++i) {
        const auto &sent = sends[i];
        check(sent.seat == i / 2 && sent.frame == (i % 2 ? Frame::snapshot : Frame::receipt) &&
                  (i == 0 || sent.delay >= sends[i - 1].delay),
              "flight send order changed");
    }
}

void report_loss(const Observation &observed, Micros downtime) {
    const auto &key = observed.latest;
    std::printf(
        "Crash %llu:%llu at tick %llu; sends (us):", static_cast<unsigned long long>(key.source),
        static_cast<unsigned long long>(key.serial),
        static_cast<unsigned long long>(key.tick.value));
    for (const auto &sent : std::span{observed.sends}.first(observed.count))
        std::printf(" %s%lld", sent.frame == Frame::defense ? "defense=" : "",
                    static_cast<long long>(sent.delay.count()));
    std::printf("; both rejoined in %lld us\n", static_cast<long long>(downtime.count()));
}

bool reap_for_recovery(Child &server, int supervisor, const Ticket &latest) {
    const auto interrupted = Clock::now();
    check(kill(server.process, SIGKILL) == 0, "active server kill failed");
    const int status = server.wait_status(3s);
    char extra{};
    check(WIFSIGNALED(status) && WTERMSIG(status) == SIGKILL &&
              recv(server.channel, &extra, 1, MSG_DONTWAIT) == 0,
          "unexpected sends or unverified exit");
    check(send_value(supervisor, interrupted), "missing crash report");
    if (receive_value<Ticket>(supervisor, phase_timeout) == latest)
        return true;
    check(send_value(supervisor, server::AuthorityInstance{}), "refusal report failed");
    return false;
}

void crash_launcher(Endpoint endpoint, Loss loss) {
    Child source([&](int fd) { live_server(endpoint, fd, loss); });
    Publication latest{};
    for (const auto tick : {1U, 2U, 2U}) {
        retain(source.channel, latest, 11, {tick});
        if (latest.ticket.serial == 3) {
            // Withhold the shot reply until the next flight step has filled the
            // remaining slot. No tick-3 result or record may precede this reply.
            check(receive_value<Tick>(source.channel, 3s) == Tick{3} &&
                      !control_ready(source.channel),
                  "flight stalled or published before the shot reply");
        }
        check(send_value(source.channel, latest.ticket), "live reply failed");
    }
    retain(source.channel, latest, 11, {3});
    Observation observed{.flight = latest.ticket};
    const auto advance = [&] {
        check(send_value(source.channel, 'n'), "next frame blocked");
        observed.record(source.channel);
    };
    // Lose the first reply after retention, or allow one frame at a time.
    if (defense_queued(loss)) {
        check(receive_value<char>(source.channel) == 'd' && !control_ready(source.channel),
              "missing local defense or premature publication");
    } else if (loss != Loss::before) {
        check(send_value(source.channel, latest.ticket), "flight reply failed");
        observed.record(source.channel);
        if (loss != Loss::receipt)
            advance();
        if (loss == Loss::both || loss == Loss::pending || loss == Loss::defense) {
            advance();
            advance();
        }
    }
    if (loss == Loss::pending || loss == Loss::defense) {
        check(send_value(source.channel, 'n'), "defense blocked");
        retain(source.channel, latest, 11, {3});
        if (loss == Loss::defense) {
            check(send_value(source.channel, latest.ticket), "defense reply failed");
            observed.record(source.channel);
        }
    }
    observed.latest = latest.ticket;
    check(send_value(endpoint.channel, observed), "missing send observations");
    // The receipt-only interruption does not wait for either client or the supervisor.
    if (loss != Loss::receipt)
        check(receive_value<char>(endpoint.channel, phase_timeout) == '!', "crash not requested");
    if (!reap_for_recovery(source, endpoint.channel, latest.ticket))
        return;
    for (const auto instance : {12U, 13U}) {
        Child replacement([&](int fd) {
            close(source.channel);
            live_server(endpoint, fd, loss, &latest);
        });
        Publication next{};
        const auto acknowledge = [&](Tick tick) {
            retain(replacement.channel, next, instance, tick);
            check(send_value(replacement.channel, next.ticket), "replacement reply failed");
        };
        acknowledge(latest.ticket.tick);
        if (instance == 12) {
            Observation resumed{};
            if (latest.ticket.serial == 4 && loss != Loss::queued_hold) {
                acknowledge({3});
                resumed.record(replacement.channel);
            }
            acknowledge({4});
            resumed.latest = next.ticket;
            for (unsigned i = 0; i < 4; ++i)
                resumed.record(replacement.channel);
            check(send_value(endpoint.channel, resumed), "resumed send observations missing");
        } else {
            acknowledge({5});
        }
        // Route the supervisor's command before the final pilot reports.
        const auto command = receive_value<char>(endpoint.channel, phase_timeout);
        if (command == 'q') {
            check(send_value(replacement.channel, 'q'), "replacement shutdown failed");
            replacement.join(8s);
            return;
        }
        check(command == '!' && instance == 12, "unexpected recovery request");
        if (!reap_for_recovery(replacement, endpoint.channel, next.ticket))
            return;
        latest = next;
    }
}

void crash_pilot(Endpoint endpoint, std::size_t seat, Loss loss) {
    const auto [fd, port] = endpoint;
    auto client = connect_client(receive_credentials(fd), port);
    const auto initial = receive<pilot::Snapshot>(*client, pilot::decode_snapshot);
    check(initial.tick == Tick{1} && initial.lease.authority == 11 &&
              initial.lease.vessel == seats[seat].vessel && send_value(fd, 'j'),
          "wrong initial pilot");
    auto latest = initial;
    for (unsigned tick = 2; tick <= 3; ++tick) {
        const auto input = drive(initial.lease, seat, {tick}, tick - 1);
        value(client->send(value(pilot::encode(input), "encode command")), "send command");
        if (tick == 3 && (loss == Loss::before || defense_queued(loss) || loss == Loss::receipt ||
                          (loss == Loss::first && seat == 1)))
            break;
        check(receive<pilot::Receipt>(*client, pilot::decode_receipt) ==
                  pilot::Receipt{input.tick, input.sequence, pilot::Verdict::applied},
              "missing applied receipt");
        latest = receive<pilot::Snapshot>(*client, pilot::decode_snapshot);
        check(latest.lease == input.lease && latest.tick == input.tick &&
                  latest.applied_sequence == input.sequence,
              "missing confirmed motion");
    }
    if (defense_queued(loss) || (seat == 1 && loss == Loss::pending)) {
        check(receive_value<char>(fd) == 'h', "no withheld publication reply");
        std::array<unsigned char, net::payload_capacity> frame{};
        const auto end = Clock::now() + 100ms;
        do {
            check(value(client->receive(frame), "pilot disconnected") == 0,
                  "result released before acknowledgement");
            std::this_thread::sleep_for(2ms);
        } while (Clock::now() < end);
    }
    const auto receive_defense = [&] {
        const auto decode = [](std::span<const unsigned char> bytes) -> Result<security::Verdict> {
            if (bytes.size() != 1 ||
                bytes.front() != static_cast<unsigned char>(security::Verdict::defense))
                return Error::invalid;
            return security::Verdict::defense;
        };
        check(receive<security::Verdict>(*client, decode) == security::Verdict::defense,
              "defense confirmation missing");
    };
    if (seat == 1 && loss == Loss::defense)
        receive_defense();
    check(send_value(fd, latest.tick), "pilot observation failed");
    for (const auto target : {4U, 5U}) {
        const auto command = receive_value<char>(fd, 4 * phase_timeout);
        if (command == 'q')
            return;
        check(command == 'c', "no reconnect");
        client.reset();
        client = connect_client(receive_credentials(fd), port);
        const auto state = receive<pilot::Snapshot>(*client, pilot::decode_snapshot);
        const auto instance = target == 4 ? 12U : 13U;
        check(state.tick == Tick{target - 1} &&
                  state.lease == pilot::Lease{instance, 2 - seat, seats[seat].vessel} &&
                  state.applied_sequence == 0,
              "wrong recovery lease or tick");
        if (latest.tick == state.tick)
            check(same_motion(latest, state), "confirmed motion lost");
        check(send_value(fd, 'j'), "rejoin not reported");
        const auto send_control = [&](pilot::Lease lease) {
            const auto input = drive(lease, seat, {target}, 1);
            value(client->send(value(pilot::encode(input), "encode control")), "send control");
            if (seat == 1 && target == 4 && lease == state.lease && loss != Loss::defense &&
                loss != Loss::pending && loss != Loss::queued_hold)
                receive_defense();
            return receive<pilot::Receipt>(*client, pilot::decode_receipt);
        };
        const pilot::Receipt denied{state.tick, 1, pilot::Verdict::denied};
        check(send_control(initial.lease) == denied, "original lease revived");
        if (target == 5)
            check(send_control(latest.lease) == denied, "first replacement lease revived");
        check(send_control(state.lease) == pilot::Receipt{{target}, 1, pilot::Verdict::applied},
              "fresh control refused");
        latest = receive<pilot::Snapshot>(*client, pilot::decode_snapshot);
        check(latest.tick == Tick{target} && latest.applied_sequence == 1 &&
                  latest.lease == state.lease && send_value(fd, latest),
              "wrong resumed pilot motion");
    }
    check(receive_value<char>(fd) == 'q', "unexpected third restart");
}

enum class Recovery : std::uint8_t { once, twice, missing, conflict, wrong_digest, prior_source };

void recover(Loss loss, Recovery recovery = Recovery::once, bool database = false) {
    const auto port = free_port();
    Child host([&](int fd) {
        if (database)
            detach_barrier();
        crash_launcher({fd, port}, loss);
    });
    Child first([&](int fd) {
        close(host.channel);
        if (database)
            detach_barrier();
        crash_pilot({fd, port}, 0, loss);
    });
    Child second([&](int fd) {
        close(host.channel);
        close(first.channel);
        if (database)
            detach_barrier();
        crash_pilot({fd, port}, 1, loss);
    });
    const auto issuer = value(dev::Issuer::create(subjects), "issuer creation failed");
    const std::array channels{first.channel, second.channel};
    admit(*issuer, host.channel, channels, false);
    const auto observed = receive_value<Observation>(host.channel);
    const auto &key = observed.latest;
    constexpr std::array counts{0U, 1U, 2U, 4U, 4U, 5U, 0U, 0U};
    const auto expected = counts.at(static_cast<std::size_t>(loss));
    check(observed.count == expected, "wrong number of sends before death");
    check_flight_sends(std::span{observed.sends}.first(std::min(expected, 4U)));
    if (loss == Loss::defense)
        check(observed.sends[4].seat == 1 && observed.sends[4].frame == Frame::defense,
              "unconfirmed same-tick defense");
    if (defense_queued(loss))
        check(send_value(first.channel, 'h'), "could not check for an early receipt");
    if (defense_queued(loss) || loss == Loss::pending)
        check(send_value(second.channel, 'h'), "could not check for an early defense");
    const bool has_defense = loss == Loss::defense || loss == Loss::pending;
    check(key.source == 11 && key.serial == (has_defense ? 5U : 4U) && key.tick == Tick{3} &&
              receive_value<Tick>(first.channel) == (expected >= 2 ? Tick{3} : Tick{2}) &&
              receive_value<Tick>(second.channel) == (expected >= 4 ? Tick{3} : Tick{2}),
          "wrong confirmation boundary");
    if (database)
        barrier("confirmed defense 3", phase_timeout);
    if (loss != Loss::receipt)
        check(send_value(host.channel, '!'), "crash not requested");
    const auto interrupted = receive_value<Clock::time_point>(host.channel);
    const auto refuse = [&](const Ticket &offered) {
        check(send_value(host.channel, offered) &&
                  receive_value<server::AuthorityInstance>(host.channel).value == 0,
              "replacement started without matching evidence");
        host.join(3s);
        char extra{};
        check(recv(host.channel, &extra, 1, MSG_DONTWAIT) == 0, "startup after refusal");
        first.finish();
        second.finish();
    };
    const bool repeat = recovery == Recovery::twice || recovery == Recovery::prior_source;
    if (!repeat && recovery != Recovery::once) {
        check(observed.flight.serial == 4 && observed.flight.tick == key.tick &&
                  observed.flight.digest != key.digest,
              "expected distinct pre-defense state");
        auto offered = recovery == Recovery::missing ? Ticket{} : observed.flight;
        if (recovery == Recovery::wrong_digest)
            offered.serial =
                key.serial; // Same source, tick and serial, but the pre-defense digest.
        return refuse(offered);
    }
    PilotPair delivered{};
    const auto readmit = [&](const Ticket &ticket, unsigned instance, Clock::time_point start) {
        if (database)
            barrier(instance == 12 ? "crashed 11" : "crashed 12", phase_timeout);
        check(send_value(host.channel, ticket) &&
                  receive_value<server::AuthorityInstance>(host.channel).value == instance &&
                  receive_value<char>(host.channel) == 'v',
              "missing verified replacement after active loss");
        if (database)
            barrier(instance == 12 ? "restored 12" : "restored 13", phase_timeout);
        check(send_value(host.channel, 'a'), "recovery admission not released");
        admit(*issuer, host.channel, channels, true);
        const auto elapsed = std::chrono::duration_cast<Micros>(Clock::now() - start);
        for (std::size_t i = 0; i < channels.size(); ++i) {
            delivered[i] = receive_value<pilot::Snapshot>(channels[i]);
            check(delivered[i].tick == Tick{ticket.tick.value + 1}, "pilot did not resume");
        }
        return elapsed;
    };
    const auto downtime = readmit(key, 12, interrupted);
    const auto replacement = receive_value<Observation>(host.channel);
    const auto &next = replacement.latest;
    const bool retry_defense = !has_defense && loss != Loss::queued_hold;
    const std::size_t offset = retry_defense ? 1 : 0;
    check(next.source == 12 && next.serial == 2 + offset && next.tick == Tick{4} &&
              next.digest != key.digest && replacement.count == 4 + offset,
          "replacement did not retain flight and collateral");
    if (retry_defense)
        check(replacement.sends[0].frame == Frame::defense && replacement.sends[0].seat == 1,
              "defense must precede resumed flight");
    check_flight_sends(std::span{replacement.sends}.subspan(offset, 4));
    Micros second_downtime{};
    if (repeat) {
        check(send_value(host.channel, '!'), "second crash not requested");
        const auto second_loss = receive_value<Clock::time_point>(host.channel);
        // The first ticket has a higher serial but names a dead authority.
        if (recovery == Recovery::prior_source)
            return refuse(key);
        second_downtime = readmit(next, 13, second_loss);
    }
    check(send_value(host.channel, 'q') && send_value(host.channel, delivered),
          "pilot result comparison failed");
    host.join(5s);
    first.finish();
    second.finish();
    if (defense_queued(loss))
        std::printf("Local defense discarded, rival %s. ",
                    retry_defense ? "fired again" : "held fire");
    report_loss(observed, downtime);
    if (repeat)
        report_loss(replacement, second_downtime);
}
} // namespace

void encounter_recovery(bool database) {
    if (database) {
        recover(Loss::defense, Recovery::twice, true);
        return;
    }
    for (const auto loss :
         {Loss::before, Loss::receipt, Loss::first, Loss::both, Loss::pending, Loss::defense})
        recover(loss);
    recover(Loss::queued_retry);
    recover(Loss::queued_hold);
    recover(Loss::both, Recovery::twice);
    recover(Loss::defense, Recovery::missing);
    recover(Loss::defense, Recovery::conflict);
    recover(Loss::defense, Recovery::wrong_digest);
    recover(Loss::both, Recovery::prior_source);
    std::puts(
        "Closed admission on missing, earlier same-tick, wrong-digest and prior-server evidence");
}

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
