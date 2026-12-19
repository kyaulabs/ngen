#pragma once
#include "core/values.hpp"
#include <algorithm>
#include <array>
#include <span>

namespace ngen::net::pilot {
struct Lease {
    std::uint64_t authority{}, version{}, vessel{};
    auto operator<=>(const Lease &) const = default;
};
struct Input {
    Lease lease;
    Tick tick;
    std::uint64_t sequence{};
    std::array<float, 3> thrust{}, rotation{};
    bool brake{};
    bool operator==(const Input &) const = default;
};
using InputWire = std::array<unsigned char, 68>;
[[nodiscard]] Result<InputWire> encode(const Input &input);
[[nodiscard]] Result<Input> decode_input(std::span<const unsigned char> frame);

struct Snapshot {
    Lease lease;
    Tick tick;
    std::uint64_t applied_sequence{}, frame{}, frame_epoch{};
    std::array<double, 3> position_metres{};
    std::array<float, 4> rotation_xyzw{0, 0, 0, 1};
    std::array<float, 3> velocity_mps{}, angular_velocity_rps{};
    bool operator==(const Snapshot &) const = default;
};
// Native authority/prediction position envelope per axis, not a v1 wire rule.
// Matches the range of frame-local replication coordinates (signed millimetres).
inline constexpr double position_limit_metres = 1'000'000;
[[nodiscard]] constexpr bool fits_native_position(const std::array<double, 3> &position) {
    return std::ranges::all_of(position, [](double axis) {
        return axis >= -position_limit_metres && axis <= position_limit_metres;
    });
}
// Private host storage only. Never a client snapshot or a network message.
using Checkpoint = std::array<unsigned char, 132>;
using SnapshotWire = std::array<unsigned char, 124>;
[[nodiscard]] Result<SnapshotWire> encode(const Snapshot &snapshot);
[[nodiscard]] Result<Snapshot> decode_snapshot(std::span<const unsigned char> frame);

enum class Verdict : std::uint8_t { applied, malformed, denied, wrong_tick, replay, busy };
struct Receipt {
    Tick tick;
    std::uint64_t sequence{};
    Verdict verdict{};
    bool operator==(const Receipt &) const = default;
};
using ReceiptWire = std::array<unsigned char, 20>;
[[nodiscard]] ReceiptWire encode(Receipt receipt);
[[nodiscard]] Result<Receipt> decode_receipt(std::span<const unsigned char> frame);
} // namespace ngen::net::pilot
