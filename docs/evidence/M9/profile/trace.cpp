// Linux x86-64 Release probe. Run timing and full-state replay separately.
#include "fleet/scenario.hpp"
#include <array>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <string_view>
#include <sys/resource.h>
#include <unistd.h>

using namespace ngen::fleet;
namespace {
constexpr unsigned steps = 360;
using Clock = std::chrono::steady_clock;
long long ns(Clock::duration elapsed) {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(elapsed).count();
}
long long cpu_ns() {
    timespec stamp{};
    if (clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &stamp))
        std::abort();
    return stamp.tv_sec * 1000000000LL + stamp.tv_nsec;
}
long resident_kib() {
    auto *file = std::fopen("/proc/self/statm", "r");
    long pages{};
    if (!file || std::fscanf(file, "%*s%ld", &pages) != 1)
        std::abort();
    std::fclose(file);
    return pages * sysconf(_SC_PAGESIZE) / 1024;
}
// Write scalar fields and packed arrays only, never structure padding.
template <class... T> void emit(const T &...values) {
    if (!((std::fwrite(&values, sizeof(T), 1, stdout) == 1) && ...))
        std::abort();
}
void dump(const Scenario &scene) {
    const auto &t = scene.totals();
    emit(t.primaries, t.fighters, t.statics, t.live_pulses, t.steps, t.sweeps, t.hits, t.misses,
         t.prior_owner_hits, t.replacements, t.ship_contacts, t.object_contacts, t.ship_rebounds,
         t.object_rebounds, t.views, t.bytes, t.distance);
    for (std::size_t slot = 0; slot < craft; ++slot) {
        const auto s = scene.state(slot);
        const auto &a = scene.activity(slot);
        emit(s.id.slot, s.id.generation, s.id.world, s.tick.value, s.position_metres,
             s.rotation_xyzw, s.velocity_mps, s.angular_velocity_rps, s.mass_kg, s.frame.id,
             s.frame.epoch, s.frame.tick.value, a.decisions, a.moves, a.launches, a.absorbed,
             a.losses);
    }
}
} // namespace
int main(int argc, char **argv) {
    if (argc != 3)
        return 2;
    const std::string_view name = argv[1], mode = argv[2];
    if ((name != "sparse" && name != "dense") || (mode != "time" && mode != "replay"))
        return 2;
    const auto density = name == "dense" ? Density::dense : Density::sparse;
    if (mode == "replay") {
        const auto scene = std::make_unique<Scenario>(density);
        for (unsigned i = 0; i < steps; ++i) {
            scene->step();
            dump(*scene);
        }
        return std::fflush(stdout) != 0;
    }
    {
        const auto warm = std::make_unique<Scenario>(density);
        for (unsigned i = 0; i < steps; ++i)
            warm->step();
    }
    std::array<long long, steps> samples{};
    const auto init = Clock::now();
    const auto scene = std::make_unique<Scenario>(density);
    const auto setup = ns(Clock::now() - init);
    const auto initial = resident_kib();
    const auto cpu_start = cpu_ns();
    const auto start = Clock::now();
    for (auto &sample : samples) {
        const auto before = Clock::now();
        scene->step();
        sample = ns(Clock::now() - before);
    }
    const auto wall = ns(Clock::now() - start);
    const auto cpu = cpu_ns() - cpu_start;
    const auto resident = resident_kib();
    rusage usage{};
    if (getrusage(RUSAGE_SELF, &usage))
        return 3;
    const auto &t = scene->totals();
    if (t.steps != 720 || t.sweeps != 7200000 || t.live_pulses != 10000 ||
        t.hits + t.misses != 120000 || t.views != 1536 || t.bytes != 141312 ||
        t.hits != (density == Density::dense ? 120000 : 81228) ||
        t.replacements != (density == Density::dense ? 7040 : 4316))
        return 4;
    std::printf("%lld,%lld,%lld,%ld,%ld,%ld", setup, wall, cpu, initial, resident, usage.ru_maxrss);
    for (const auto sample : samples)
        std::printf(",%lld", sample);
    std::puts("");
}
