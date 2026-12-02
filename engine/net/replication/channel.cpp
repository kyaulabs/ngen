#include "net/replication/channel.hpp"
#include <algorithm>
#include <bit>
#include <concepts>

namespace ngen::net::replication {
namespace {
constexpr unsigned char state_tag = 0x43, feedback_tag = 0x44, version = 1;
constexpr auto removed = Priority::absent;

template <std::unsigned_integral U> void put(std::span<unsigned char> to, U value) {
    for (std::size_t i = 0; i < sizeof(U); ++i) {
        to[i] = static_cast<unsigned char>(value & 0xffU);
        value >>= 8U;
    }
}

template <std::unsigned_integral U> U get(std::span<const unsigned char> from) {
    U value{};
    for (std::size_t i = 0; i < sizeof(U); ++i)
        value |= static_cast<U>(from[i]) << (8U * i);
    return value;
}

std::span<const EntityState> active(const View &view) {
    return std::span{view.items}.first(view.count);
}

void write_record(std::span<unsigned char> bytes, const EntityState &item) {
    put(bytes, item.id);
    for (std::size_t axis = 0; axis < item.position_mm.size(); ++axis)
        put(bytes.subspan(8 + axis * 4), std::bit_cast<std::uint32_t>(item.position_mm[axis]));
    bytes[20] = static_cast<unsigned char>(item.priority);
}

Result<EntityState> read_record(std::span<const unsigned char> bytes, bool delta) {
    EntityState item{.id = get<std::uint64_t>(bytes),
                     .position_mm = {},
                     .priority = static_cast<Priority>(bytes[20])};
    if (!item.id || bytes[21] || bytes[22] || bytes[23] || item.priority > Priority::nearby ||
        (!delta && item.priority == removed))
        return Error::invalid;
    for (std::size_t axis = 0; axis < item.position_mm.size(); ++axis) {
        const auto mm =
            std::bit_cast<std::int32_t>(get<std::uint32_t>(bytes.subspan(8 + axis * 4)));
        if (mm < -coordinate_limit_mm || mm > coordinate_limit_mm ||
            (item.priority == removed && mm))
            return Error::invalid;
        item.position_mm[axis] = mm;
    }
    return item;
}

struct Update {
    Tick tick, base;
    View changes;
};

Result<Update> decode(std::span<const unsigned char> bytes) {
    if (bytes.size() < header_bytes || bytes[0] != state_tag || bytes[1] != version ||
        bytes[2] > 1 || bytes[3] > view_capacity ||
        bytes.size() != header_bytes + record_bytes * bytes[3])
        return Error::invalid;
    Update update{
        {get<std::uint64_t>(bytes.subspan(4))}, {get<std::uint64_t>(bytes.subspan(12))}, {}};
    if (update.tick <= update.base || (bytes[2] == 1) != (update.base.value != 0))
        return Error::invalid;
    std::uint64_t previous{};
    for (std::size_t index = 0; index < bytes[3]; ++index) {
        const auto entry =
            read_record(bytes.subspan(header_bytes + index * record_bytes, record_bytes),
                        update.base.value != 0);
        const auto *item = std::get_if<EntityState>(&entry);
        if (!item || item->id <= previous)
            return Error::invalid;
        previous = item->id;
        update.changes.items[update.changes.count++] = *item;
    }
    return update;
}
} // namespace

FeedbackWire encode(Feedback feedback) {
    FeedbackWire wire{feedback_tag, version, static_cast<unsigned char>(feedback.response), 0};
    put(std::span{wire}.subspan(4), feedback.tick.value);
    return wire;
}

Result<Frame> Sender::publish(Tick tick, std::span<const Candidate> world) {
    if (tick <= sent_tick_)
        return Error::order;
    const auto selected = select(interest_, world);
    const auto *view = std::get_if<View>(&selected);
    if (!view)
        return std::get<Error>(selected);
    std::array<EntityState, 2 * view_capacity> changes{};
    std::size_t count{};
    const auto now = active(*view);
    const auto prior = active(sent_);
    const bool has_base = status_ == Status::acknowledged;
    if (has_base) {
        for (const auto &item : prior) {
            if (std::ranges::find(now, item.id, &EntityState::id) == now.end())
                changes[count++] = {item.id, {}, removed};
        }
        for (const auto &item : now) {
            const auto old = std::ranges::find(prior, item.id, &EntityState::id);
            if (old == prior.end() || *old != item)
                changes[count++] = item;
        }
    }
    const bool delta = has_base && count < now.size();
    const auto patch = std::span{changes}.first(count);
    if (delta)
        std::ranges::sort(patch, {}, &EntityState::id);
    const auto output = delta ? std::span<const EntityState>(patch) : now;
    Frame frame;
    frame.storage_[0] = state_tag;
    frame.storage_[1] = version;
    frame.storage_[2] = static_cast<unsigned char>(delta);
    frame.storage_[3] = static_cast<unsigned char>(output.size());
    auto wire = std::span{frame.storage_};
    put(wire.subspan(4), tick.value);
    put(wire.subspan(12), delta ? sent_tick_.value : 0);
    for (std::size_t index = 0; index < output.size(); ++index)
        write_record(wire.subspan(header_bytes + index * record_bytes, record_bytes),
                     output[index]);
    frame.size_ = header_bytes + output.size() * record_bytes;
    sent_ = *view;
    sent_tick_ = tick;
    status_ = Status::waiting;
    return frame;
}

Result<std::monostate> Sender::feedback(std::span<const unsigned char> bytes) {
    if (bytes.size() != FeedbackWire{}.size() || bytes[0] != feedback_tag || bytes[1] != version ||
        bytes[2] > static_cast<unsigned char>(Response::refresh) || bytes[3])
        return Error::invalid;
    const Tick tick{get<std::uint64_t>(bytes.subspan(4))};
    if (!tick.value || tick != sent_tick_ || status_ == Status::refresh)
        return Error::stale;
    status_ = static_cast<Response>(bytes[2]) == Response::refresh ? Status::refresh
                                                                   : Status::acknowledged;
    return std::monostate{};
}

Result<Feedback> Receiver::apply(std::span<const unsigned char> bytes) {
    const auto decoded = decode(bytes);
    const auto *update = std::get_if<Update>(&decoded);
    if (!update || !controlled_)
        return Error::invalid;
    if (update->tick <= tick_)
        return Error::stale;
    const bool delta = update->base.value != 0;
    if (delta && update->base != tick_)
        return Feedback{update->tick, Response::refresh};
    View next_view;
    const auto changes = active(update->changes);
    const auto prior = active(view_);
    if (delta) {
        for (const auto &item : prior) {
            if (std::ranges::find(changes, item.id, &EntityState::id) == changes.end())
                next_view.items[next_view.count++] = item;
        }
    }
    for (const auto &item : changes) {
        if (item.priority == removed) {
            if (std::ranges::find(prior, item.id, &EntityState::id) == prior.end())
                return Error::invalid;
        } else {
            if (next_view.count == view_capacity)
                return Error::capacity;
            next_view.items[next_view.count++] = item;
        }
    }
    const auto next = std::span{next_view.items}.first(next_view.count);
    bool found_own{};
    for (const auto &item : next) {
        const bool own = item.id == controlled_;
        if (own != (item.priority == Priority::controlled))
            return Error::invalid;
        found_own |= own;
    }
    if (!found_own)
        return Error::invalid;
    std::ranges::sort(next, {}, &EntityState::id);
    view_ = next_view;
    tick_ = update->tick;
    return Feedback{tick_, Response::applied};
}
} // namespace ngen::net::replication
