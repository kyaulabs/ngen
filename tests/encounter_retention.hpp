#pragma once
#include "net/protocol/pilot_bytes.hpp"
#include "sdk_consumer/maintenance.hpp"
#include "server/checkpoint_digest.hpp"
#include "server/encounter_authority.hpp"

namespace ngen::test::loopback {
// Same-executable, private launcher channel only. A tick is not a publication:
// a later shot or defense at that tick needs its own acknowledgement.
struct Ticket {
    std::uint64_t source{}, serial{};
    Tick tick{};
    server::EncounterAuthority::Digest digest{};
    bool operator==(const Ticket &) const = default;
};
struct Publication {
    Ticket ticket;
    server::EncounterAuthority::Checkpoint bytes;
};

// The optional ledger drill can pause each phase before admission. Allow
// one such pause plus provisioning when waiting for the first new record.
inline constexpr auto phase_timeout = 16s;

// Only the launcher reads this channel. Require the scripted publication
// order and check the native source/tick binding before replacing the cut.
inline void retain(int channel, Publication &latest, std::uint64_t source, Tick tick) {
    const auto next = receive_value<Publication>(channel, 2 * phase_timeout);
    const auto &key = next.ticket;
    const auto &prior = latest.ticket;
    using Authority = server::EncounterAuthority;
    Authority::Digest digest{};
    constexpr auto offset = Authority::prefix - 6 * sizeof(std::uint64_t);
    net::pilot::detail::Reader in(std::span{next.bytes}.subspan(offset));
    check(source && key.source == source && key.tick == tick && tick >= prior.tick &&
              prior.serial != UINT64_MAX && key.serial == prior.serial + 1 &&
              in.read<std::uint64_t>() == source && in.read<std::uint64_t>() == tick.value &&
              server::detail::checksum(next.bytes, digest) && digest == key.digest &&
              key.digest != prior.digest,
          "invalid live publication");
    latest = next;
}

class Retention {
  public:
    using Authority = server::EncounterAuthority;
    using ResultFrame = std::variant<std::monostate, Authority::Updates, security::Verdict>;
    Retention(int channel, Authority &owner, server::AuthorityInstance instance)
        : channel_(channel), owner_(owner), source_(instance.value) {}

    // Check space before invoking the mutation. Leave the queue closed if a
    // change, capture, send or acknowledgement fails. Never retry past a gap.
    template <class Change> bool stage(Change change) {
        check(!closed_, "retention closed");
        if (serial_ - released_ == slots_.size())
            return false;
        closed_ = true;
        check(serial_ != UINT64_MAX, "publication number exhausted");
        auto &slot = slots_[serial_ % slots_.size()];
        slot.result = change();
        const auto cut = value(owner_.capture(), "live capture failed");
        slot.record = {{source_, ++serial_, owner_.encounter().boundary().tick, cut.digest},
                       cut.bytes};
        if (serial_ - released_ == 1)
            dispatch(slot.record);
        closed_ = false;
        return true;
    }

    ResultFrame release() {
        check(!closed_, "retention closed");
        closed_ = true;
        const auto &head = slots_[released_ % slots_.size()];
        check(released_ < serial_ && receive_value<Ticket>(channel_) == head.record.ticket,
              "wrong publication acknowledged");
        if (++released_ < serial_)
            dispatch(slots_[released_ % slots_.size()].record);
        closed_ = false;
        return head.result;
    }

  private:
    struct Slot {
        Publication record;
        ResultFrame result;
    };
    void dispatch(const Publication &record) const {
        check(send(channel_, &record, sizeof(record), MSG_DONTWAIT | MSG_NOSIGNAL) ==
                  static_cast<ssize_t>(sizeof(record)),
              "live publication failed");
    }
    const int channel_;
    Authority &owner_;
    const std::uint64_t source_;
    std::uint64_t serial_{}, released_{};
    std::array<Slot, 2> slots_{};
    bool closed_{};
};
} // namespace ngen::test::loopback
