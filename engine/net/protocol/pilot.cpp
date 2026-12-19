#include "net/protocol/pilot.hpp"
#include "net/protocol/pilot_bytes.hpp"
#include <algorithm>
#include <cmath>

namespace ngen::net::pilot {
namespace {
constexpr unsigned char input_tag = 0x40, snapshot_tag = 0x41, receipt_tag = 0x42;
constexpr unsigned char version = 1;
constexpr std::size_t header_size = 4;
using detail::Reader;
using detail::Writer;

bool matches(std::span<const unsigned char> bytes, std::size_t size, unsigned char tag) {
    return bytes.size() == size && bytes[0] == tag && bytes[1] == version && bytes[3] == 0;
}

bool valid(const Input &input) {
    const auto axis = [](float value) { return std::isfinite(value) && std::abs(value) <= 1.F; };
    return input.lease.authority && input.lease.version && input.lease.vessel && input.tick.value &&
           input.sequence && std::ranges::all_of(input.thrust, axis) &&
           std::ranges::all_of(input.rotation, axis);
}
bool valid(const Snapshot &snapshot) {
    const auto finite = [](auto value) { return std::isfinite(value); };
    return snapshot.lease.authority && snapshot.lease.version && snapshot.lease.vessel &&
           snapshot.frame && std::ranges::all_of(snapshot.position_metres, finite) &&
           std::ranges::all_of(snapshot.rotation_xyzw, finite) &&
           std::ranges::all_of(snapshot.velocity_mps, finite) &&
           std::ranges::all_of(snapshot.angular_velocity_rps, finite);
}
} // namespace

Result<InputWire> encode(const Input &input) {
    if (!valid(input))
        return Error::invalid;
    InputWire frame{input_tag, version, static_cast<unsigned char>(input.brake), 0};
    Writer out(std::span{frame}.subspan<header_size>());
    out.write(input.lease.authority);
    out.write(input.lease.version);
    out.write(input.lease.vessel);
    out.write(input.tick.value);
    out.write(input.sequence);
    out.real(input.thrust);
    out.real(input.rotation);
    return frame;
}

Result<Input> decode_input(std::span<const unsigned char> frame) {
    if (!matches(frame, InputWire{}.size(), input_tag) || frame[2] > 1)
        return Error::invalid;
    Reader in(frame.subspan<header_size>());
    Input result{};
    result.lease = {in.read<std::uint64_t>(), in.read<std::uint64_t>(), in.read<std::uint64_t>()};
    result.tick = Tick{in.read<std::uint64_t>()};
    result.sequence = in.read<std::uint64_t>();
    in.real(result.thrust);
    in.real(result.rotation);
    result.brake = frame[2] == 1;
    if (!valid(result))
        return Error::invalid;
    return result;
}

Result<SnapshotWire> encode(const Snapshot &snapshot) {
    if (!valid(snapshot))
        return Error::invalid;
    SnapshotWire frame{snapshot_tag, version, 0, 0};
    Writer out(std::span{frame}.subspan<header_size>());
    out.write(snapshot.lease.authority);
    out.write(snapshot.lease.version);
    out.write(snapshot.lease.vessel);
    out.write(snapshot.tick.value);
    out.write(snapshot.applied_sequence);
    out.write(snapshot.frame);
    out.write(snapshot.frame_epoch);
    out.real(snapshot.position_metres);
    out.real(snapshot.rotation_xyzw);
    out.real(snapshot.velocity_mps);
    out.real(snapshot.angular_velocity_rps);
    return frame;
}

Result<Snapshot> decode_snapshot(std::span<const unsigned char> frame) {
    if (!matches(frame, SnapshotWire{}.size(), snapshot_tag) || frame[2] != 0)
        return Error::invalid;
    Reader in(frame.subspan<header_size>());
    Snapshot result{};
    result.lease = {in.read<std::uint64_t>(), in.read<std::uint64_t>(), in.read<std::uint64_t>()};
    result.tick = Tick{in.read<std::uint64_t>()};
    result.applied_sequence = in.read<std::uint64_t>();
    result.frame = in.read<std::uint64_t>();
    result.frame_epoch = in.read<std::uint64_t>();
    in.real(result.position_metres);
    in.real(result.rotation_xyzw);
    in.real(result.velocity_mps);
    in.real(result.angular_velocity_rps);
    if (!valid(result))
        return Error::invalid;
    return result;
}

ReceiptWire encode(Receipt receipt) {
    ReceiptWire frame{receipt_tag, version, static_cast<unsigned char>(receipt.verdict), 0};
    Writer out(std::span{frame}.subspan<header_size>());
    out.write(receipt.tick.value);
    out.write(receipt.sequence);
    return frame;
}

Result<Receipt> decode_receipt(std::span<const unsigned char> frame) {
    if (!matches(frame, ReceiptWire{}.size(), receipt_tag) ||
        frame[2] > static_cast<unsigned char>(Verdict::busy))
        return Error::invalid;
    Reader in(frame.subspan<header_size>());
    return Receipt{Tick{in.read<std::uint64_t>()}, in.read<std::uint64_t>(),
                   static_cast<Verdict>(frame[2])};
}
} // namespace ngen::net::pilot
