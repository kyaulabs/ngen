#pragma once
#include "sdk_consumer/loopback_fixture.hpp"
#include <cstring>

namespace ngen::fleet {
// One real loopback peer, separate from the 32 simulated views. The owner
// pumps the listener between ticks; the peer never performs simulation work.
class Heartbeat final : public net::ListenerEvents {
    using Wall = std::chrono::steady_clock;
    using Child = test::loopback::Child;
    using Fixture = test::loopback::Fixture;
    static constexpr int lifetime = 285;
    static void reflect(const Fixture &fixture, int fd) {
        using namespace test::loopback;
        const auto port = receive_value<std::uint16_t>(fd, std::chrono::seconds(30));
        std::unique_ptr<net::Client> client;
        std::array<unsigned char, net::payload_capacity> bytes{};
        while (!control_ready(fd)) {
            if (!client)
                client = std::get<std::unique_ptr<net::Client>>(
                    net::Client::connect(fixture.credential(false, 5, lifetime), port, 4));
            const auto status = client->poll();
            if (status == net::ClientStatus::closed)
                client.reset();
            else if (status == net::ClientStatus::admitted) {
                const auto frame = client->receive(bytes);
                if (frame == Result<std::size_t>{Error::closed})
                    client.reset();
                else if (const auto size = std::get<std::size_t>(frame))
                    (void)std::get<std::monostate>(client->send(std::span{bytes}.first(size)));
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    }

    void joined(net::Peer peer) noexcept override {
        if (peer.admission <= peer_.admission)
            failed_ = true;
        peer_ = peer;
        ++admissions;
    }
    void left(net::Peer) noexcept override {
        if (!renewing_)
            failed_ = true;
    }
    void received(net::Peer peer, std::span<const unsigned char> bytes) noexcept override {
        if (peer_ != peer || !pending_ || bytes.size() != sizeof(sequence_) ||
            std::memcmp(bytes.data(), &sequence_, sizeof(sequence_)) != 0) {
            failed_ = true;
            return;
        }
        pending_ = false;
        const auto delay =
            std::chrono::duration_cast<std::chrono::nanoseconds>(Wall::now() - sent_);
        max_echo = std::max(max_echo, delay);
        ++echoes;
        std::fprintf(stderr, "echo=%llu delay_ns=%lld\n", static_cast<unsigned long long>(echoes),
                     static_cast<long long>(delay.count()));
    }

    Fixture fixture_;
    Child child_{[this](int fd) { reflect(fixture_, fd); }};
    std::unique_ptr<net::Listener> listener_;
    net::Peer peer_{};
    Wall::time_point sent_{};
    std::uint64_t sequence_{};
    bool pending_{}, failed_{}, renewing_{};
    Wall::time_point renewal_{}, previous_{};

  public:
    std::uint64_t echoes{}, admissions{};
    std::chrono::nanoseconds max_echo{}, max_poll{};
    std::size_t peak_queue{};

    // Fork at construction before initializing physics; admit after warmup.
    void start() {
        using namespace test::loopback;
        const auto port = free_port();
        constexpr std::array<std::uint64_t, 1> allowed{5};
        listener_ = std::get<std::unique_ptr<net::Listener>>(
            net::Listener::open(fixture_.credential(true, 4, lifetime), port, allowed, 1, this));
        check(send_value(child_.channel, port), "heartbeat startup failed");
        const auto end = Wall::now() + std::chrono::seconds(4);
        while (!listener_->poll().active) {
            check(Wall::now() < end && !failed_, "heartbeat admission failed");
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        // Include a real renewal even in the short smoke test.
        previous_ = Wall::now();
        renewal_ = previous_ + std::chrono::seconds(1);
    }

    void poll(bool sending = true) {
        using namespace test::loopback;
        const auto status = listener_->poll();
        const auto now = Wall::now();
        max_poll = std::max(max_poll,
                            std::chrono::duration_cast<std::chrono::nanoseconds>(now - previous_));
        previous_ = now;
        check(max_poll < std::chrono::seconds(1), "heartbeat poll stalled");
        if (renewing_) {
            check(now - renewal_ < std::chrono::seconds(1), "heartbeat readmission stalled");
            if (!status.active)
                return;
            std::fprintf(stderr, "admission=%llu gap_ns=%lld\n",
                         static_cast<unsigned long long>(admissions),
                         static_cast<long long>((now - renewal_).count()));
            renewal_ = now + std::chrono::seconds(180);
            renewing_ = false;
        }
        check(!failed_ && status.active == 1 && max_echo < std::chrono::seconds(1) &&
                  (!pending_ || now - sent_ < std::chrono::seconds(1)),
              "heartbeat lost or stalled");
        if (sending && !pending_ && now >= renewal_) {
            (void)std::get<std::monostate>(
                listener_->renew(fixture_.credential(true, 4, lifetime).issue_leaf));
            renewing_ = true;
            renewal_ = now;
            listener_->disconnect(peer_);
            return;
        }
        if (sending && !pending_ && (!sequence_ || now - sent_ >= std::chrono::milliseconds(100))) {
            sent_ = now;
            pending_ = true;
            ++sequence_;
            std::array<unsigned char, sizeof(sequence_)> bytes{};
            std::memcpy(bytes.data(), &sequence_, bytes.size());
            (void)std::get<std::monostate>(listener_->send(peer_, bytes));
            const auto sample = std::get<net::QueueSample>(listener_->sample(peer_));
            peak_queue = std::max(peak_queue, sample.pending_bytes + sample.unacknowledged_bytes);
        }
    }

    void finish() {
        poll(false);
        while (pending_ || renewing_) {
            poll(false);
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        test::loopback::check(echoes && echoes == sequence_, "incomplete heartbeat trace");
        child_.finish();
    }
};
} // namespace ngen::fleet
