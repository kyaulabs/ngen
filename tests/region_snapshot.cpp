#include "net/protocol/pilot_bytes.hpp"
#include "region_probe.hpp"
#include "sdk_consumer/maintenance.hpp"
#include <cstdio>

namespace ngen::test::region {
using loopback::check;
using loopback::value;
namespace pilot = net::pilot;
constexpr std::array peers{net::Peer{1, 17}, net::Peer{3, 23}};

pilot::Input drive(std::size_t i, Tick tick) {
    return {{11, peers[i].admission, seats[i].vessel},
            tick,
            20 * (i + 1) + tick.value,
            {i == 0 ? 1.F : .5F},
            {i == 0 ? 1.F : -1.F}};
}

// The uninterrupted control runs the same two steps, without a migration.
void queue(Authority &owner) {
    for (const auto peer : peers)
        (void)value(owner.grant(peer), "grant");
    for (const Tick tick : {Tick{2}, Tick{3}}) {
        for (std::size_t i = 0; i < seats.size(); ++i) {
            const auto wire = value(pilot::encode(drive(i, tick)), "encode");
            check(!owner.submit(peers[i], wire), "input refused");
        }
        if (tick == Tick{2}) {
            (void)value(owner.step(), "first step");
            const security::Action shot{security::Source::projectile, combat::Ship::rival,
                                        security::Spread::chain};
            check(value(owner.act(peers[0], drive(0, tick).lease, tick, shot), "shot") ==
                      security::Verdict::crime,
                  "missing crime");
        }
    }
}

Authority::Migration freeze() {
    auto owner = value(Authority::create(seats, {11}, field), "source");
    queue(*owner);
    auto saved = value(owner->quiesce(transfer), "quiesce");
    check(saved.tick == Tick{3} && std::get<Error>(owner->step()) == Error::closed,
          "source not stopped at tick 3");
    return saved;
}

Authority::Recovered load(const Authority::Migration &saved, server::AuthorityInstance instance,
                          Authority::Transfer key) {
    auto restored = value(
        Authority::recover(key, seats, instance, {3}, saved.digest, saved.bytes, field), "recover");
    auto &owner = *restored.owner;
    const auto &game = owner.encounter();
    check(restored.frame.tick == Tick{3} && restored.frame.epoch == 1 &&
              value(owner.contacts(), "contact") == pressed && game.crimes().size() == 1 &&
              game.traces().size() == 1 && game.traces()[0].reserved &&
              game.health().rival.hull == 80 && game.health().bystander.hull == 100,
          "incomplete shared cut");
    return restored;
}

void fly(Authority::Recovered restored, server::AuthorityInstance instance, bool handoff = false) {
    auto &owner = *restored.owner;
    const auto &game = owner.encounter();
    for (std::size_t i = 0; i < seats.size(); ++i) {
        const auto state = value(owner.grant(peers[i]), "fresh grant");
        const auto previous = drive(i, {3});
        check(restored.pilots[i].active && restored.pilots[i].lease == previous.lease &&
                  restored.pilots[i].applied == previous && state.lease.vessel == seats[i].vessel &&
                  state.lease.authority == instance.value && state.applied_sequence == 0,
              "pilot or command mismatch");
    }
    auto control = value(Authority::create(seats, {11}, field), "control");
    queue(*control);
    (void)value(control->step(), "control drain");
    for (std::uint64_t tick = 3; tick <= 123; ++tick) {
        if (tick != 3) {
            if (handoff && tick == 4) {
                for (std::size_t i = 0; i < peers.size(); ++i) {
                    auto command = drive(i, {4});
                    const auto wire = value(pilot::encode(command), "old input");
                    check(owner.submit(peers[i], wire) ==
                              pilot::Receipt{{3}, command.sequence, pilot::Verdict::denied},
                          "old control revived");
                    check(!control->submit(peers[i], wire), "control input refused");
                    command.lease = value(owner.grant(peers[i]), "resume control").lease;
                    command.sequence = 1;
                    check(!owner.submit(peers[i], value(pilot::encode(command), "fresh input")),
                          "fresh control refused");
                }
            }
            (void)value(control->step(), "control step");
            const auto updates = value(owner.step(), "restored step");
            for (const auto &update : updates) {
                if (handoff && tick == 4)
                    check(update.receipt == pilot::Receipt{{4}, 1, pilot::Verdict::applied},
                          "missing fresh flight command");
                else
                    check(!update.receipt, "input replayed");
            }
        }
        check(value(control->contacts(), "control contacts") == value(owner.contacts(), "contacts"),
              "contact diverged");
        for (const auto peer : peers) {
            const auto a = value(control->grant(peer), "control state");
            const auto b = value(owner.grant(peer), "recovered state");
            check(a.tick == Tick{tick} && a.tick == b.tick &&
                      a.position_metres == b.position_metres &&
                      a.rotation_xyzw == b.rotation_xyzw && a.velocity_mps == b.velocity_mps &&
                      a.angular_velocity_rps == b.angular_velocity_rps,
                  "motion diverged");
        }
        check(game.health() == control->encounter().health() &&
                  std::ranges::equal(game.crimes(), control->encounter().crimes()),
              "combat diverged");
    }
    check(game.crimes().size() == 2 && game.crimes()[1].cause == 1 &&
              game.crimes()[1].when.tick == Tick{4} && game.health().bystander.hull == 80,
          "collateral attribution");
}

void read_exact(std::span<unsigned char> bytes) {
    check(std::fread(bytes.data(), 1, bytes.size(), stdin) == bytes.size(), "short record");
}

void report(char phase) {
    check(std::fputc(phase, stdout) != EOF && std::fflush(stdout) == 0, "phase report");
}

void publish(const Authority::Migration &saved) {
    for (const auto bytes : {std::span<const unsigned char>{saved.digest},
                             std::span<const unsigned char>{saved.bytes}})
        check(std::fwrite(bytes.data(), 1, bytes.size(), stdout) == bytes.size(), "publish");
    check(std::fflush(stdout) == 0, "flush");
}

unsigned char decision(const Authority::Digest &expected, std::uint64_t epoch, bool allow_retry) {
    std::array<unsigned char, 9 + Authority::Digest{}.size()> grant{};
    read_exact(grant);
    pilot::detail::Reader in(grant);
    const auto writer = in.byte();
    check((writer == 'n' || writer == 's') && in.read<std::uint64_t>() == epoch + 1 &&
              std::ranges::equal(std::span{grant}.subspan(9), expected),
          "wrong owner, epoch or snapshot");
    if (!allow_retry)
        check(std::fgetc(stdin) == EOF && !std::ferror(stdin), "extra grant bytes");
    return writer;
}

// One prepared transfer. The coordinator binds each private pipe to one role.
void resume(const Authority::Migration &saved, unsigned char writer,
            server::AuthorityInstance instance) {
    std::optional<Authority::Recovered> candidate;
    if (writer == 's') {
        candidate = load(saved, instance);
        report('L'); // Loaded, but neither granted control nor stepped.
    }
    check(decision(saved.digest) == writer, "wrong owner");
    // On abort the waiting source builds a fresh owner only after the decision.
    fly(candidate ? std::move(*candidate) : load(saved, instance), instance, true);
    std::puts("resumed 4");
}
} // namespace ngen::test::region

// Private fixture pipes only. Never feed externally supplied solver bytes here.
int main(int argc, char **argv) try {
    using namespace ngen::test::region;
    if (argc == 1) {
        fly(load(freeze(), {12}), {12});
        return 0;
    }
    if (argc != 2)
        return 2;
    const std::string_view mode{argv[1]};
    if (mode == "--route" || mode == "--trial") {
        routing(mode == "--trial");
    } else if (mode == "--publish" || mode == "--source") {
        const auto saved = freeze();
        publish(saved);
        Authority::Digest ack{};
        read_exact(ack);
        check(ack == saved.digest, "wrong acknowledgement");
        if (mode == "--source")
            resume(saved, 'n', {13});
    } else if (mode == "--recover" || mode == "--destination" || mode == "--restart-source" ||
               mode == "--restart-destination") {
        if (mode == "--destination")
            report('R');
        Authority::Migration saved;
        read_exact(saved.digest);
        read_exact(saved.bytes);
        if (mode == "--destination")
            resume(saved, 's', {12});
        else if (mode == "--restart-source")
            resume(saved, 'n', {13});
        else if (mode == "--restart-destination")
            resume(saved, 's', {13});
        else
            fly(load(saved, {12}), {12});
    } else {
        return 2;
    }
    check(std::fgetc(stdin) == EOF && !std::ferror(stdin), "extra bytes");
    return 0;
} catch (const std::exception &error) {
    std::fprintf(stderr, "Region snapshot: %s\n", error.what());
    return 1;
}
