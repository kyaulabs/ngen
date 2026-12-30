#pragma once
#include "server/encounter_authority.hpp"

namespace ngen::test::region {
using Authority = server::EncounterAuthority;
inline constexpr Authority::Transfer transfer{7, 1, 81};
inline constexpr Authority::Seats seats{{{1, 42}, {3, 43}}};
inline constexpr std::array wall{physics::Box{.position_metres = {3.0805, 0, 0}, .dynamic = false}};
inline constexpr server::EncounterField field{{{{-4.1605, 0, 0}, {}}}, wall};
inline constexpr Authority::Contacts pressed{true, {false, true}};

Authority::Recovered load(const Authority::Migration &saved, server::AuthorityInstance instance,
                          Authority::Transfer key = transfer);
void publish(const Authority::Migration &saved);
void read_exact(std::span<unsigned char> bytes);
void report(char phase);
unsigned char decision(const Authority::Digest &expected, std::uint64_t epoch = transfer.epoch,
                       bool allow_retry = false);
void routing(bool trial);
} // namespace ngen::test::region
