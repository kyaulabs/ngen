#pragma once
#include "net/replication/interest.hpp"

namespace ngen::net::replication {
class Frame {
  public:
    [[nodiscard]] std::span<const unsigned char> bytes() const & {
        return std::span{storage_}.first(size_);
    }
    std::span<const unsigned char> bytes() const && = delete;

  private:
    friend class Sender;
    std::array<unsigned char, max_payload> storage_{};
    std::size_t size_{};
};

enum class Response : std::uint8_t { applied, refresh };
struct Feedback {
    Tick tick;
    Response response{};
    bool operator==(const Feedback &) const = default;
};
using FeedbackWire = std::array<unsigned char, 12>;
[[nodiscard]] FeedbackWire encode(Feedback feedback);

// One owner thread, one admission and one fixed frame. The host supplies the
// budget, filters candidates for authorization, and routes feedback from this
// recipient only. Discard the channel on disconnect, reassignment or rebase.
// On a failed enqueue, publish the next tick rather than retrying the old one.
// The next view is full unless the latest tick was acknowledged. There is no
// bulk payload path; assets stay in the independent cache/channel.
class Sender {
  public:
    explicit Sender(Interest interest) : interest_(interest) {}
    [[nodiscard]] Result<Frame> publish(Tick tick, std::span<const Candidate> world);
    [[nodiscard]] Result<std::monostate> feedback(std::span<const unsigned char> bytes);

  private:
    enum class Status : std::uint8_t { waiting, acknowledged, refresh };
    Interest interest_;
    View sent_{};
    Tick sent_tick_{};
    Status status_{Status::waiting};
};

// Install an entire valid view atomically. A delta with an absent baseline
// yields a refresh request, not a partial view. Older snapshots are ignored.
class Receiver {
  public:
    explicit Receiver(std::uint64_t controlled) : controlled_(controlled) {}
    [[nodiscard]] Result<Feedback> apply(std::span<const unsigned char> bytes);
    [[nodiscard]] View view() const { return view_; }
    [[nodiscard]] Tick tick() const { return tick_; }

  private:
    std::uint64_t controlled_{};
    View view_{};
    Tick tick_{};
};
} // namespace ngen::net::replication
