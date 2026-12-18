#include "soak.hpp"
#include "heartbeat.hpp"
#include "schedule.hpp"
#include <barrier>
#include <charconv>
#include <ctime>
#include <exception>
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

using screen::Digest;
using screen::Lane;
using screen::Memory;
std::ostream &operator<<(std::ostream &out, const Memory &m) {
    return out << ',' << m.rss << ',' << m.peak << ',' << m.allocated << ',' << m.mapped;
}
Memory memory() {
    long pages{}, resident{};
    const auto size = sysconf(_SC_PAGESIZE);
    rusage usage{};
    if (size <= 0 || !(std::ifstream("/proc/self/statm") >> pages >> resident) ||
        getrusage(RUSAGE_SELF, &usage))
        throw std::runtime_error("process memory unavailable");
    const auto heap = mallinfo2();
    return {resident * size / 1024, usage.ru_maxrss, heap.uordblks, heap.hblkhd};
}

void print_digest(const Digest &digest) {
    constexpr std::string_view hex = "0123456789abcdef";
    for (const auto byte : digest)
        std::cout << hex[static_cast<unsigned>(byte) >> 4U]
                  << hex[static_cast<unsigned>(byte) & 15U];
}

// Compare only like builds. Hash scalar fields and packed arrays, not padding,
// elapsed times or independently allocated world handles. Totals are in the CSV.
Digest snapshot(const Trial &trial, bool write, bool screen) {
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
    Digest digest{};
    unsigned length{};
    if (EVP_DigestFinal_ex(hash.get(), digest.data(), &length) != 1 || length != digest.size())
        throw std::runtime_error("fleet digest finalization failed");
    if (write) {
        std::cout << ',' << decisions << ',' << launches << ',' << moves << ',' << absorbed << ',';
        print_digest(digest);
    }
    return digest;
}

void validate(const Totals &t, Time stamp) {
    if (stamp.flight.value != t.steps || t.sweeps != projectiles * t.steps ||
        t.live_pulses != projectiles ||
        t.views != t.steps / (flight_hz / interest_hz) * recipients ||
        t.bytes != t.views * view_bytes || t.primaries != ships || t.fighters != escorts ||
        t.statics != obstacles)
        throw std::runtime_error("incomplete fleet step");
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
        validate(t, stamp);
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
        std::cout << memory();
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

void report(const std::array<Lane, 2> &lanes, unsigned offers) {
    screen::summarize(std::cerr, lanes, offers);
    std::cout.exceptions(std::ios::failbit | std::ios::badbit);
    std::cout << std::setprecision(17)
              << "lane,world,tick,deadline_ns,end_ns,work_ns,sweeps,live,hits,misses,prior,losses,"
                 "ship,object,ship_rebounds,object_rebounds,metres,views,bytes,rss_kib,peak_kib,"
                 "allocated,mapped,state\n";
    for (unsigned id = 0; id < lanes.size(); ++id) {
        const auto &lane = lanes[id];
        for (const auto &s : lane.samples) {
            const auto &t = s.totals;
            std::cout << id << ',' << lane.world << ',' << t.steps << ',' << s.deadline.count()
                      << ',' << s.end.count() << ',' << s.work.count() << ',' << t.sweeps << ','
                      << t.live_pulses << ',' << t.hits << ',' << t.misses << ','
                      << t.prior_owner_hits << ',' << t.replacements << ',' << t.ship_contacts
                      << ',' << t.object_contacts << ',' << t.ship_rebounds << ','
                      << t.object_rebounds << ',' << t.distance << ',' << t.views << ',' << t.bytes
                      << s.usage << ',';
            if (t.steps % flight_hz == 0)
                print_digest(s.state);
            std::cout << '\n';
        }
    }
    std::cout.flush();
}

void measure(std::span<Lane> lanes, std::span<const std::unique_ptr<Trial>> trials,
             Wall::time_point start, unsigned offers, const std::stop_token &stop) {
    std::array<Playback, 2> clients;
    const auto elapsed = [&] {
        return std::chrono::duration_cast<Clock::Elapsed>(Wall::now() - start);
    };
    for (unsigned k = 1; k <= offers && !stop.stop_requested(); ++k) {
        for (unsigned i = 0; i < lanes.size(); ++i) {
            auto &lane = lanes[i];
            const auto release = screen::Period{k} + lane.phase;
            const auto cutoff =
                std::chrono::floor<Clock::Elapsed>(screen::Period{offers + 1} + lane.phase);
            auto before = elapsed();
            while (before < release) {
                std::this_thread::sleep_for(1ms);
                before = elapsed();
            }
            if (before >= cutoff)
                continue;
            auto &trial = *trials[i];
            trial.step(0);
            const auto &t = trial.scene.totals();
            const Time stamp{{t.steps}, Scale::full};
            (void)std::get<std::monostate>(clients[i].receive(stamp, elapsed()));
            const auto after = elapsed();
            validate(t, stamp);
            const auto deadline = std::chrono::floor<Clock::Elapsed>(release + screen::Period{1});
            lane.samples.push_back({deadline, after, after - before, t, memory(),
                                    stamp.rules_due() ? snapshot(trial, false, true) : Digest{}});
        }
    }
}

void schedule(Density density, unsigned seconds, bool parallel) {
    const unsigned offers = seconds * region_hz;
    std::array<Lane, 2> lanes{};
    if (!parallel)
        lanes[1].phase = screen::Quantum{1};

    // Shared warmup, measurement and drain boundaries, no per-step rendezvous.
    std::array<Wall::time_point, 3> times{};
    std::array<std::clock_t, 3> cpu{};
    std::size_t phase{};
    std::barrier gate(parallel ? 2 : 1, [&]() noexcept {
        times[phase] = Wall::now();
        cpu[phase] = std::clock();
        ++phase;
    });
    std::stop_source cancel;
    const auto owner = [&](std::span<Lane> local) {
        bool finished = false;
        try {
            for (auto &lane : local) {
                lane.owner = std::this_thread::get_id();
                auto warm = std::make_unique<Scenario>(density);
                for (unsigned step = 0; step < 2 * region_hz; ++step)
                    warm->step();
            }
            gate.arrive_and_wait();
            std::array<std::unique_ptr<Trial>, 2> trials;
            for (unsigned i = 0; i < local.size(); ++i) {
                trials[i] = std::make_unique<Trial>(density);
                local[i].world = trials[i]->scene.state(0).id.world;
                local[i].samples.reserve(offers);
            }
            gate.arrive_and_wait();
            measure(local, trials, times[1], offers, cancel.get_token());
            gate.arrive_and_wait();
            finished = true;
            for (unsigned i = 0; i < local.size(); ++i) {
                trials[i]->drain();
                const auto &t = trials[i]->scene.totals();
                local[i].resolved = t.hits + t.misses;
            }
        } catch (...) {
            local.front().error = std::current_exception();
            cancel.request_stop();
            if (!finished)
                gate.arrive_and_drop();
        }
    };
    const auto warmup = Wall::now();
    if (parallel) {
        std::jthread peer(owner, std::span(lanes).last(1));
        owner(std::span(lanes).first(1));
    } else
        owner(lanes);
    for (const auto &lane : lanes)
        if (lane.error)
            std::rethrow_exception(lane.error);
    const auto &[init, start, end] = times;
    if (cpu[1] < 0 || cpu[2] <= cpu[1])
        throw std::runtime_error("process clock unavailable");
    std::cerr << "warm_ns=" << (init - warmup).count() << " setup_ns=" << (start - init).count()
              << " wall_ns=" << (end - start).count()
              << " cpu_ns=" << (cpu[2] - cpu[1]) * 1000000000LL / CLOCKS_PER_SEC << '\n';
    report(lanes, offers);
}
} // namespace

int main(int argc, char **argv) try {
    if (argc != 4 && argc != 5)
        throw std::invalid_argument(
            "fleet_soak sparse|dense 1|0.5|0.25|overload|regions|staggered|parallel SECONDS "
            "[COUNT]");
    const std::string_view name = argv[1], rate = argv[2];
    const auto density = name == "dense" ? Density::dense : Density::sparse;
    const auto seconds = number(argv[3], 1800);
    if (name != "sparse" && name != "dense")
        throw std::invalid_argument("invalid fleet density");
    if (argc == 4 && (rate == "staggered" || rate == "parallel")) {
        schedule(density, number(argv[3], 60), rate == "parallel");
    } else if (argc == 5 && rate == "regions") {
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
