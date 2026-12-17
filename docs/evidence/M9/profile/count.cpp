// Separate Linux x86-64 link audit. Count requests from the static objects only.
#include "fleet/scenario.hpp"
#include <cstdio>
#include <cstdlib>
#include <new>
#include <string_view>

namespace {
std::size_t calls{}, bytes{};
void note(std::size_t size) {
    ++calls;
    bytes += size;
}
} // namespace
extern "C" {
void *__real_malloc(std::size_t);
void *__real_realloc(void *, std::size_t);
int __real_posix_memalign(void **, std::size_t, std::size_t);
void *__real__Znwm(std::size_t);
void *__real__ZnwmSt11align_val_t(std::size_t, std::align_val_t);
void *__wrap_malloc(std::size_t size) {
    note(size);
    return __real_malloc(size);
}
void *__wrap_realloc(void *ptr, std::size_t size) {
    note(size);
    return __real_realloc(ptr, size);
}
int __wrap_posix_memalign(void **ptr, std::size_t alignment, std::size_t size) {
    note(size);
    return __real_posix_memalign(ptr, alignment, size);
}
void *__wrap__Znwm(std::size_t size) {
    note(size);
    return __real__Znwm(size);
}
void *__wrap__ZnwmSt11align_val_t(std::size_t size, std::align_val_t alignment) {
    note(size);
    return __real__ZnwmSt11align_val_t(size, alignment);
}
}

int main(int argc, char **argv) {
    using namespace ngen::fleet;
    if (argc != 2)
        return 2;
    const auto density = std::string_view(argv[1]) == "dense" ? Density::dense : Density::sparse;
    const auto scene = std::make_unique<Scenario>(density);
    const auto initial_calls = calls, initial_bytes = bytes;
    for (unsigned i = 0; i < 360; ++i)
        scene->step();
    if (scene->totals().sweeps != 7200000 || !initial_calls)
        return 3;
    std::printf("%zu,%zu,%zu,%zu\n", initial_calls, initial_bytes, calls - initial_calls,
                bytes - initial_bytes);
}
