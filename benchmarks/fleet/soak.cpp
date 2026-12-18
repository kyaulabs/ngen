#include "soak.hpp"
#include "heartbeat.hpp"
#include <charconv>
#include <ctime>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <malloc.h>
#include <openssl/evp.h>
#include <span>
#include <string_view>
#include <sys/resource.h>
#include <thread>
#include <unistd.h>
#include <vector>

namespace {
using namespace ngen;
using namespace ngen::fleet;
using namespace ngen::region;

unsigned number(std::string_view arg, unsigned limit) {
    unsigned value{};
    const auto begin = arg.data();
    const auto end = begin + arg.size();
    const auto result = std::from_chars(begin, end, value);
    if (result.ec != std::errc{} || result.ptr != end || !value || value > limit)
        throw std::invalid_argument("invalid soak length or pressure");
    return value;
}

using Wall = std::chrono::steady_clock;
using namespace std::chrono_literals;

long long cpu_ns() {
    timespec stamp{};
    if (clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &stamp))
        throw std::runtime_error("process clock unavailable");
    return stamp.tv_sec * 1000000000LL + stamp.tv_nsec;
}

void memory() {
    long pages{}, resident{};
    const auto size = sysconf(_SC_PAGESIZE);
    rusage usage{};
    if (size <= 0 || !(std::ifstream("/proc/self/statm") >> pages >> resident) ||
        getrusage(RUSAGE_SELF, &usage))
        throw std::runtime_error("process memory unavailable");
    const auto heap = mallinfo2();
    std::cout << ',' << resident * size / 1024 << ',' << usage.ru_maxrss << ',' << heap.uordblks
              << ',' << heap.hblkhd;
}

// Compare only like builds. Hash scalar fields and packed arrays, not padding,
// elapsed times or independently allocated world handles. Totals are in the CSV.
std::array<unsigned char, 32> snapshot(const Trial &trial, bool write, bool screen) {
    std::unique_ptr<EVP_MD_CTX, decltype(&EVP_MD_CTX_free)> hash(EVP_MD_CTX_new(), EVP_MD_CTX_free);
    if (!hash || EVP_DigestInit_ex(hash.get(), EVP_sha256(), nullptr) != 1)
        throw std::runtime_error("fleet digest initialization failed");
    const auto add = [&](const auto &...fields) {
        if (!((EVP_DigestUpdate(hash.get(), &fields, sizeof(fields)) == 1) && ...))
            throw std::runtime_error("fleet digest update failed");
    };
    const auto support = trial.port.state();
    add(support.hull, support.ships, support.parts);
    const auto &scene = trial.scene;
    const auto seconds = scene.totals().steps / flight_hz;
    const auto world = scene.state(0).id.world;
    std::uint64_t decisions{}, launches{}, moves{}, absorbed{}, losses{};
    for (std::size_t i = 0; i < craft; ++i) {
        const auto body = scene.state(i);
        const auto &a = scene.activity(i);
        if (body.id.world != world || body.frame.id != world || body.id.slot != i ||
            body.id.generation != 1 + a.losses || body.tick.value != scene.totals().steps ||
            a.decisions != ai_hz * seconds || a.launches != effects_per_craft * (1 + seconds) ||
            !a.moves)
            throw std::runtime_error("fleet slot activity mismatch");
        // World::create assigns a process-local frame ID. Normalize only the
        // screen so the original one-world B7 digest remains reproducible.
        const std::uint64_t frame = screen ? 0 : body.frame.id;
        add(body.id.slot, body.id.generation, body.tick.value, body.position_metres,
            body.rotation_xyzw, body.velocity_mps, body.angular_velocity_rps, body.mass_kg, frame,
            body.frame.epoch, body.frame.tick.value, a.decisions, a.launches, a.moves, a.absorbed,
            a.losses);
        decisions += a.decisions;
        launches += a.launches;
        moves += a.moves;
        absorbed += a.absorbed;
        losses += a.losses;
    }
    if (losses != scene.totals().replacements ||
        launches != scene.totals().hits + scene.totals().misses + projectiles)
        throw std::runtime_error("fleet accounting mismatch");
    std::array<unsigned char, 32> digest{};
    unsigned length{};
    if (EVP_DigestFinal_ex(hash.get(), digest.data(), &length) != 1 || length != digest.size())
        throw std::runtime_error("fleet digest finalization failed");
    if (write) {
        std::cout << ',' << decisions << ',' << launches << ',' << moves << ',' << absorbed << ',';
        constexpr std::string_view hex = "0123456789abcdef";
        for (const auto byte : digest)
            std::cout << hex[static_cast<unsigned>(byte) >> 4U]
                      << hex[static_cast<unsigned>(byte) & 15U];
    }
    return digest;
}

struct Load {
    unsigned rounds{}, regions{};
};

void run(Density density, Clock clock, unsigned seconds, Load load = {}) {
    const auto [rounds, regions] = load;
    std::optional<Heartbeat> heartbeat;
    if (rounds)
        heartbeat.emplace();
    const auto count = std::max(1U, regions);
    const auto warmup = Wall::now();
    {
        std::vector<std::unique_ptr<Scenario>> warm(count);
        for (auto &scene : warm)
            scene = std::make_unique<Scenario>(density);
        for (unsigned i = 0; i < 2 * region_hz; ++i)
            for (auto &scene : warm)
                scene->step();
    }
    const auto init = Wall::now();
    std::vector<std::unique_ptr<Trial>> trials(count);
    for (unsigned i = 0; i < count; ++i) {
        trials[i] = std::make_unique<Trial>(density);
        const auto world = trials[i]->scene.state(0).id.world;
        for (unsigned j = 0; j < i; ++j)
            if (trials[j]->scene.state(0).id.world == world)
                throw std::runtime_error("fleet regions share a physics domain");
    }
    const auto &trial = trials.front();
    const auto &t = trial->scene.totals();
    std::cerr << "warm_ns=" << (init - warmup).count()
              << " setup_ns=" << (Wall::now() - init).count() << '\n';
    if (heartbeat)
        heartbeat->start();
    std::vector<Playback> clients(count);
    std::cout.exceptions(std::ios::failbit | std::ios::badbit);
    if (regions)
        std::cout << "regions,deadline_ns,";
    std::cout << std::setprecision(17)
              << "tick,divisor,next,end_ns,work_ns,cpu_ns,sweeps,live,hits,misses,prior,losses,"
                 "ship,object,ship_rebounds,object_rebounds,metres,views,bytes,shots_refused,"
                 "views_refused,echoes,max_echo_ns,peak_queue,admissions,max_poll_ns,rss_kib,peak_"
                 "kib,allocated,mapped,"
                 "decisions,launches,moves,absorbed,state\n";
    const auto cpu = cpu_ns();
    const auto start = Wall::now();
    const auto elapsed = [&] {
        return std::chrono::duration_cast<Clock::Elapsed>(Wall::now() - start);
    };
    const auto stop = std::chrono::seconds(seconds);
    const auto offered = static_cast<std::uint64_t>(seconds) * region_hz;
    const auto last_deadline = screen::deadline(offered);
    std::uint64_t late{};
    for (;;) {
        if (heartbeat)
            heartbeat->poll();
        const auto before = elapsed();
        // A screen offers 30 synchronized batches per second. Stop admitting
        // work at the last deadline, but never abandon an in-progress batch.
        if (regions && before >= last_deadline)
            break;
        const auto completed = t.steps / (flight_hz / region_hz);
        const bool ready =
            regions ? screen::due(before, completed) : std::get<bool>(clock.begin(before));
        if (!ready) {
            std::this_thread::sleep_for(1ms);
            continue;
        }
        const auto divisor = static_cast<unsigned>(clock.published().scale);
        // Six simulated seconds under load, ten to recover. Even during recovery
        // each pilot still attempts an excess shot and the roster stays full.
        const auto heavy = t.steps / flight_hz % 16 < 6;
        for (auto &entry : trials)
            entry->step(heavy ? rounds : std::min(rounds, 1U), clock.published().scale);
        const auto stamp =
            regions ? Time{{t.steps}, Scale::full} : std::get<Time>(clock.finish(elapsed()));
        for (auto &client : clients)
            (void)std::get<std::monostate>(client.receive(stamp, elapsed()));
        const auto after = elapsed();
        if (stamp.flight.value != t.steps || t.sweeps != projectiles * t.steps ||
            t.live_pulses != projectiles ||
            t.views != t.steps / (flight_hz / interest_hz) * recipients ||
            t.bytes != t.views * view_bytes || t.primaries != ships || t.fighters != escorts ||
            t.statics != obstacles)
            throw std::runtime_error("incomplete fleet step");
        if (regions) {
            for (const auto &other : std::span(trials).subspan(1))
                if (other->scene.totals() != t)
                    throw std::runtime_error("region totals diverged");
            const auto deadline = screen::deadline(completed + 1);
            late += after > deadline;
            std::cout << regions << ',' << deadline.count() << ',';
        }
        std::cout << t.steps << ',' << divisor << ',' << static_cast<unsigned>(stamp.scale) << ','
                  << after.count() << ',' << (after - before).count() << ',' << cpu_ns() - cpu
                  << ',' << t.sweeps << ',' << t.live_pulses << ',' << t.hits << ',' << t.misses
                  << ',' << t.prior_owner_hits << ',' << t.replacements << ',' << t.ship_contacts
                  << ',' << t.object_contacts << ',' << t.ship_rebounds << ',' << t.object_rebounds
                  << ',' << t.distance << ',' << t.views << ',' << t.bytes << ','
                  << trial->refused_shots << ',' << trial->refused_views << ','
                  << (heartbeat ? heartbeat->echoes : 0) << ','
                  << (heartbeat ? heartbeat->max_echo.count() : 0) << ','
                  << (heartbeat ? heartbeat->peak_queue : 0) << ','
                  << (heartbeat ? heartbeat->admissions : 0) << ','
                  << (heartbeat ? heartbeat->max_poll.count() : 0);
        memory();
        if (stamp.rules_due()) {
            const auto expected = snapshot(*trial, true, regions != 0);
            for (const auto &other : std::span(trials).subspan(1))
                if (snapshot(*other, false, true) != expected)
                    throw std::runtime_error("region state diverged");
        } else
            std::cout << ",,,,,";
        std::cout << '\n';
        if (rounds ? after >= stop
                   : t.steps * divisor >= static_cast<std::uint64_t>(seconds) * flight_hz)
            break;
    }
    if (t.steps == 0)
        throw std::runtime_error("no region steps completed");
    std::cout.flush();
    std::cerr << "wall_ns=" << elapsed().count() << " cpu_ns=" << cpu_ns() - cpu
              << " ticks=" << t.steps << '\n';
    if (heartbeat) {
        heartbeat->finish();
        rusage child{};
        if (getrusage(RUSAGE_CHILDREN, &child))
            throw std::runtime_error("heartbeat peer usage unavailable");
        const auto micros = [](timeval time) { return time.tv_sec * 1000000LL + time.tv_usec; };
        std::cerr << "echoes=" << heartbeat->echoes << " admissions=" << heartbeat->admissions
                  << " max_echo_ns=" << heartbeat->max_echo.count()
                  << " max_poll_ns=" << heartbeat->max_poll.count()
                  << " peak_queue=" << heartbeat->peak_queue
                  << " peer_cpu_us=" << micros(child.ru_utime) + micros(child.ru_stime)
                  << " peer_peak_kib=" << child.ru_maxrss << '\n';
    }
    const auto batches = t.steps / (flight_hz / region_hz);
    std::uint64_t total_resolved{};
    for (auto &entry : trials) {
        entry->drain();
        const auto &finished = entry->scene.totals();
        total_resolved += finished.hits + finished.misses;
    }
    if (regions)
        std::cerr << "late=" << late << " unserved=" << offered - batches
                  << " total_resolved=" << total_resolved << '\n';
    std::cerr << "resolved=" << t.hits + t.misses << " outstanding=" << t.live_pulses << '\n';
}
} // namespace

int main(int argc, char **argv) try {
    if (argc != 4 && argc != 5)
        throw std::invalid_argument(
            "fleet_soak sparse|dense 1|0.5|0.25|overload|regions SECONDS [COUNT]");
    const std::string_view name = argv[1], rate = argv[2];
    const auto density = name == "dense" ? Density::dense : Density::sparse;
    const auto seconds = number(argv[3], 1800);
    if (name != "sparse" && name != "dense")
        throw std::invalid_argument("invalid fleet density");
    if (argc == 5 && rate == "regions") {
        run(density, Clock(Scale::full), seconds, {.regions = number(argv[4], 6)});
    } else if (argc == 5 && density == Density::dense && rate == "overload") {
        run(density, Clock{}, seconds, {.rounds = number(argv[4], 1024)});
    } else {
        if (argc != 4 || (rate != "1" && rate != "0.5" && rate != "0.25"))
            throw std::invalid_argument("invalid fleet mode");
        const auto scale = rate == "1" ? Scale::full : rate == "0.5" ? Scale::half : Scale::quarter;
        run(density, Clock(scale), seconds);
    }
} catch (const std::exception &error) {
    std::cerr << "Fleet soak: " << error.what() << '\n';
    return 1;
}
