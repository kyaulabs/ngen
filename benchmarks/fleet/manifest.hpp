#pragma once
#include <array>
#include <cstddef>
#include <cstdint>

namespace ngen::fleet {
// B7 reference inputs. The same catalog and seed apply to both densities.
inline constexpr std::uint32_t reference_seed = 80627;
inline constexpr unsigned region_hz = 30, flight_hz = 60, ai_hz = 5, interest_hz = 4;
inline constexpr std::size_t recipients = 32, view_bytes = 92;
inline constexpr std::size_t ships = 200, escorts = 800, craft = ships + escorts;
inline constexpr std::size_t effects_per_craft = 10, projectiles = craft * effects_per_craft;
inline constexpr std::size_t obstacles = 5000;
inline constexpr unsigned lifetime_steps = 60, interval_steps = 6;
static_assert(lifetime_steps == interval_steps * effects_per_craft);

enum class Density : std::uint8_t { sparse, dense };
struct Fit {
    std::size_t count;
    float length, width;
    double mass;
    unsigned hull, shield;
};
// Length along X, square transverse section. Each consecutive four slots form
// two adjacent friendly pairs on opposite sides of the same corridor.
inline constexpr std::array fits{Fit{120, 12, 6, 12000, 24, 6}, Fit{60, 24, 10, 40000, 36, 8},
                                 Fit{20, 48, 16, 160000, 48, 10}, Fit{800, 4, 2, 1000, 12, 2}};
inline constexpr double opposing_distance = 120;
inline constexpr double pulse_range = 128;
struct Spacing {
    double gap, outer_clearance;
};
inline constexpr Spacing sparse{36, 24}, dense{.8, 1.5};
} // namespace ngen::fleet
