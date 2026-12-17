// Attribution only, separate from uninstrumented wall/CPU timing. Linux x86-64.
#include "fleet/scenario.hpp"
#include <atomic>
#include <csignal>
#include <cstdio>
#include <dlfcn.h>
#include <string_view>
#include <sys/time.h>
#include <ucontext.h>

namespace {
std::atomic<unsigned> count{};
std::atomic<std::uintptr_t> pcs[65536]{};
static_assert(decltype(count)::is_always_lock_free &&
              std::atomic<std::uintptr_t>::is_always_lock_free);
void record(int, siginfo_t *, void *context) {
    const auto slot = count.fetch_add(1, std::memory_order_relaxed);
    if (slot < std::size(pcs))
        pcs[slot].store(static_cast<std::uintptr_t>(
                            static_cast<ucontext_t *>(context)->uc_mcontext.gregs[REG_RIP]),
                        std::memory_order_relaxed);
}
} // namespace
int main(int argc, char **argv) {
    using namespace ngen::fleet;
    if (argc != 2)
        return 2;
    const auto density = std::string_view(argv[1]) == "dense" ? Density::dense : Density::sparse;
    struct sigaction action{};
    action.sa_sigaction = record;
    action.sa_flags = SA_SIGINFO;
    sigemptyset(&action.sa_mask);
    if (sigaction(SIGPROF, &action, nullptr))
        return 3;
    const itimerval start{{0, 1000}, {0, 1000}}, stop{};
    for (unsigned trial = 0; trial <= 9; ++trial) {
        auto scene = std::make_unique<Scenario>(density);
        if (trial && setitimer(ITIMER_PROF, &start, nullptr))
            return 4;
        for (unsigned i = 0; i < 360; ++i)
            scene->step();
        if (setitimer(ITIMER_PROF, &stop, nullptr))
            return 5;
        if (scene->totals().sweeps != 7200000 || scene->totals().live_pulses != 10000)
            return 6;
    }
    if (count > std::size(pcs) || !count)
        return 7;
    for (unsigned i = 0; i < count; ++i) {
        const auto pc = pcs[i].load();
        Dl_info symbol{};
        dladdr(reinterpret_cast<const void *>(pc), &symbol);
        std::printf("%lx %s\n", static_cast<unsigned long>(pc),
                    symbol.dli_sname ? symbol.dli_sname : "-");
    }
}
