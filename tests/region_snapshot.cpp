#include "sdk_consumer/maintenance.hpp"
#include "server/encounter_authority.hpp"
#include <cstdio>

namespace {
using namespace ngen;
using test::loopback::check;
using test::loopback::value;
using Authority = server::EncounterAuthority;
namespace pilot = net::pilot;
constexpr Authority::Transfer transfer{7, 1, 81};
constexpr Authority::Seats seats{{{1, 42}, {3, 43}}};
constexpr std::array peers{net::Peer{1, 17}, net::Peer{3, 23}};
constexpr std::array wall{physics::Box{.position_metres = {3.0805, 0, 0}, .dynamic = false}};
constexpr server::EncounterField field{{{{-4.1605, 0, 0}, {}}}, wall};
constexpr Authority::Contacts pressed{true, {false, true}};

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

void verify(const Authority::Migration &saved) {
    auto restored =
        value(Authority::recover(transfer, seats, {12}, {3}, saved.digest, saved.bytes, field),
              "recover");
    auto &owner = *restored.owner;
    const auto &game = owner.encounter();
    check(restored.frame.tick == Tick{3} && restored.frame.epoch == 1 &&
              value(owner.contacts(), "contact") == pressed && game.crimes().size() == 1 &&
              game.traces().size() == 1 && game.traces()[0].reserved &&
              game.health().rival.hull == 80 && game.health().bystander.hull == 100,
          "incomplete shared cut");
    for (std::size_t i = 0; i < seats.size(); ++i) {
        const auto state = value(owner.grant(peers[i]), "fresh grant");
        const auto previous = drive(i, {3});
        check(restored.pilots[i].active && restored.pilots[i].lease == previous.lease &&
                  restored.pilots[i].applied == previous && state.lease.vessel == seats[i].vessel &&
                  state.lease.authority == 12 && state.applied_sequence == 0,
              "pilot or command mismatch");
    }
    auto control = value(Authority::create(seats, {11}, field), "control");
    queue(*control);
    (void)value(control->step(), "control drain");
    for (std::uint64_t tick = 3; tick <= 123; ++tick) {
        if (tick != 3) {
            (void)value(control->step(), "control coast");
            const auto coast = value(owner.step(), "restored coast");
            check(!coast[0].receipt && !coast[1].receipt, "input replayed");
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
} // namespace

// Private fixture pipes only. Never feed externally supplied solver bytes here.
int main(int argc, char **argv) try {
    if (argc == 1) {
        verify(freeze());
        return 0;
    } else if (argc == 2 && std::string_view{argv[1]} == "--publish") {
        const auto saved = freeze();
        for (const auto bytes : {std::span<const unsigned char>{saved.digest},
                                 std::span<const unsigned char>{saved.bytes}})
            check(std::fwrite(bytes.data(), 1, bytes.size(), stdout) == bytes.size(), "publish");
        check(std::fflush(stdout) == 0, "flush");
        Authority::Digest ack{};
        read_exact(ack);
        check(ack == saved.digest, "wrong acknowledgement");
    } else if (argc == 2 && std::string_view{argv[1]} == "--recover") {
        Authority::Migration saved;
        read_exact(saved.digest);
        read_exact(saved.bytes);
        verify(saved);
    } else {
        return 2;
    }
    check(std::fgetc(stdin) == EOF && !std::ferror(stdin), "extra bytes");
    return 0;
} catch (const std::exception &error) {
    std::fprintf(stderr, "Region snapshot: %s\n", error.what());
    return 1;
}
