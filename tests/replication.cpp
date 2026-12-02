#include "net/replication/channel.hpp"
#include <algorithm>
#include <catch2/catch_test_macros.hpp>
#include <span>

using namespace ngen;
namespace replication = net::replication;
using replication::Candidate;
using replication::Feedback;
using replication::Interest;
using replication::Priority;
using replication::Response;

TEST_CASE("interest reserves payload capacity for controlled and immediate threat state") {
    constexpr std::array world{Candidate{20, {0, 0, 0}},    Candidate{7, {9000, 0, 0}, true},
                               Candidate{31, {500, 0, 0}},  Candidate{25, {-500, 0, 0}},
                               Candidate{99, {1100, 0, 0}}, Candidate{11, {600, 0, 0}}};
    constexpr Interest interest{20, 1000, 92};
    const auto state = std::get<replication::View>(replication::select(interest, world));
    REQUIRE(state.count == 3);
    CHECK(state.items[0] == replication::EntityState{7, {9000, 0, 0}, Priority::threat});
    CHECK(state.items[1] == replication::EntityState{20, {0, 0, 0}, Priority::controlled});
    CHECK(state.items[2] == replication::EntityState{25, {-500, 0, 0}, Priority::nearby});

    const auto second = std::get<replication::View>(replication::select({99, 100}, world));
    REQUIRE(second.count == 2);
    CHECK(second.items[0].id == 7);
    CHECK(second.items[1].id == 99);
}

TEST_CASE("acknowledged view deltas remove leavers and add entrants atomically") {
    replication::Sender sender({100, 1000});
    replication::Receiver receiver(100);
    auto world =
        std::array{Candidate{100, {}}, Candidate{7, {2000, 0, 0}, true}, Candidate{40, {200, 0, 0}},
                   Candidate{50, {300, 0, 0}}, Candidate{99, {1001, 0, 0}}};
    const auto first = std::get<replication::Frame>(sender.publish(Tick{1}, world));
    CHECK(first.bytes().size() == 116);
    const auto reply = std::get<Feedback>(receiver.apply(first.bytes()));
    CHECK(reply == Feedback{Tick{1}, Response::applied});
    REQUIRE(std::holds_alternative<std::monostate>(sender.feedback(replication::encode(reply))));
    world[2].position_mm[0] = 1001;
    world[4].position_mm[0] = 1000;
    const auto changed = std::get<replication::Frame>(sender.publish(Tick{2}, world));
    CHECK(changed.bytes().size() == 68);
    CHECK(receiver.apply(changed.bytes()) ==
          Result<Feedback>{Feedback{Tick{2}, Response::applied}});
    const auto view = receiver.view();
    REQUIRE(view.count == 4);
    CHECK(view.items[0].id == 7);
    CHECK(view.items[1].id == 50);
    CHECK(view.items[2].id == 99);
    CHECK(view.items[3].id == 100);
    CHECK(receiver.apply(first.bytes()) == Result<Feedback>{Error::stale});
    CHECK(receiver.tick() == Tick{2});
}

TEST_CASE("lost feedback does not repeat a delta based on a retired view") {
    replication::Sender sender({100, 1000});
    replication::Receiver receiver(100);
    auto world = std::array{Candidate{100, {}}, Candidate{7, {2000, 0, 0}, true},
                            Candidate{40, {200, 0, 0}}};
    const auto first = std::get<replication::Frame>(sender.publish(Tick{1}, world));
    const auto reply = std::get<Feedback>(receiver.apply(first.bytes()));
    REQUIRE(std::holds_alternative<std::monostate>(sender.feedback(replication::encode(reply))));
    ++world[1].position_mm[0];
    const auto next = std::get<replication::Frame>(sender.publish(Tick{2}, world));
    REQUIRE(next.bytes().size() == 44);
    REQUIRE(receiver.apply(next.bytes()) == Result<Feedback>{Feedback{Tick{2}, Response::applied}});
    ++world[1].position_mm[0];
    const auto recovery = std::get<replication::Frame>(sender.publish(Tick{3}, world));
    CHECK(receiver.apply(recovery.bytes()) ==
          Result<Feedback>{Feedback{Tick{3}, Response::applied}});
    CHECK(receiver.view().items[0] == replication::EntityState{7, {2002, 0, 0}, Priority::threat});
}

TEST_CASE("missing baselines request a full view without importing or clearing state") {
    replication::Sender sender({100, 1000});
    replication::Receiver receiver(100), missing(100);
    auto world = std::array{Candidate{100, {}}, Candidate{7, {2000, 0, 0}, true},
                            Candidate{40, {200, 0, 0}}};
    const auto first = std::get<replication::Frame>(sender.publish(Tick{1}, world));
    const auto reply = std::get<Feedback>(receiver.apply(first.bytes()));
    REQUIRE(std::holds_alternative<std::monostate>(sender.feedback(replication::encode(reply))));
    world[0].position_mm[2] = -100;
    const auto next = std::get<replication::Frame>(sender.publish(Tick{2}, world));
    const auto request = std::get<Feedback>(missing.apply(next.bytes()));
    CHECK(request == Feedback{Tick{2}, Response::refresh});
    CHECK(missing.tick() == Tick{});
    CHECK(missing.view().count == 0);
    REQUIRE(std::holds_alternative<std::monostate>(sender.feedback(replication::encode(request))));
    CHECK(sender.feedback(replication::encode({Tick{2}, Response::applied})) ==
          Result<std::monostate>{Error::stale});
    const auto recovered = std::get<replication::Frame>(sender.publish(Tick{3}, world));
    CHECK(recovered.bytes().size() == 92);
    REQUIRE(missing.apply(recovered.bytes()) ==
            Result<Feedback>{Feedback{Tick{3}, Response::applied}});
    CHECK(missing.view().items[2] ==
          replication::EntityState{100, {0, 0, -100}, Priority::controlled});
    CHECK(missing.apply(next.bytes()) == Result<Feedback>{Error::stale});
}

TEST_CASE("saturated per-client budgets prefer all critical state over nearby churn") {
    std::array<Candidate, replication::candidate_capacity> world{};
    world[0] = Candidate{20, {-1000000000, 0, 0}};
    world[1] = Candidate{10, {1000000000, 1000000000, 1000000000}, true};
    for (std::size_t index = 2; index < world.size(); ++index)
        world[index] =
            Candidate{100 + index, {-1000000000 + static_cast<std::int32_t>(index), 0, 0}};
    replication::Sender sender({20, 100, 68});
    replication::Receiver receiver(20);
    for (std::uint64_t tick = 1; tick <= 80; ++tick) {
        --world[1].position_mm[0];
        world[2 + tick % 60].position_mm[1] = static_cast<std::int32_t>(tick);
        const auto frame = std::get<replication::Frame>(sender.publish(Tick{tick}, world));
        CHECK(frame.bytes().size() <= 68);
        const auto answer = std::get<Feedback>(receiver.apply(frame.bytes()));
        REQUIRE(answer == Feedback{Tick{tick}, Response::applied});
        REQUIRE(
            std::holds_alternative<std::monostate>(sender.feedback(replication::encode(answer))));
        const auto view = receiver.view();
        REQUIRE(view.count == 2);
        CHECK(view.items[0] ==
              replication::EntityState{10, world[1].position_mm, Priority::threat});
        CHECK(view.items[1].id == 20);
    }
    world[2].immediate_threat = true;
    CHECK(std::get<Error>(sender.publish(Tick{81}, world)) == Error::capacity);
    world[2].immediate_threat = false;
    const auto corrected = std::get<replication::Frame>(sender.publish(Tick{81}, world));
    CHECK(receiver.apply(corrected.bytes()) ==
          Result<Feedback>{Feedback{Tick{81}, Response::applied}});
}

TEST_CASE("invalid frames cannot change receiver state or install invalid feedback") {
    replication::Sender sender({1, 100});
    replication::Receiver receiver(1);
    constexpr std::array world{Candidate{1, {}}, Candidate{2, {-100, 0, 0}}};
    const auto frame = std::get<replication::Frame>(sender.publish(Tick{1}, world));
    for (std::size_t size = 0; size < frame.bytes().size(); ++size)
        CHECK(receiver.apply(frame.bytes().first(size)) == Result<Feedback>{Error::invalid});
    constexpr std::array corrupt{std::pair{0U, 0U},  std::pair{1U, 2U},  std::pair{2U, 2U},
                                 std::pair{3U, 5U},  std::pair{12U, 1U}, std::pair{20U, 0U},
                                 std::pair{40U, 3U}, std::pair{41U, 1U}, std::pair{44U, 1U}};
    for (const auto &[offset, changed] : corrupt) {
        std::array<unsigned char, 68> bytes{};
        std::ranges::copy(frame.bytes(), bytes.begin());
        bytes.at(offset) = static_cast<unsigned char>(changed);
        CHECK(receiver.apply(bytes) == Result<Feedback>{Error::invalid});
    }
    CHECK(receiver.tick() == Tick{});
    CHECK(receiver.view().count == 0);
    const auto ok = std::get<Feedback>(receiver.apply(frame.bytes()));
    auto reply = replication::encode(ok);
    reply[3] = 1;
    CHECK(sender.feedback(reply) == Result<std::monostate>{Error::invalid});
    CHECK(sender.feedback(replication::encode({Tick{2}, Response::applied})) ==
          Result<std::monostate>{Error::stale});
    auto invalid_world = world;
    invalid_world[1].id = 1;
    CHECK(std::get<Error>(sender.publish(Tick{2}, invalid_world)) == Error::invalid);
    invalid_world[1].id = 2;
    invalid_world[1].position_mm[2] = replication::coordinate_limit_mm + 1;
    CHECK(std::get<Error>(sender.publish(Tick{2}, invalid_world)) == Error::invalid);
    const auto still_full = std::get<replication::Frame>(sender.publish(Tick{2}, world));
    CHECK(still_full.bytes().size() == 68);
}
