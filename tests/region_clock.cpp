#include "simulation/region_clock.hpp"
#include <bit>
#include <catch2/catch_test_macros.hpp>

namespace {
using namespace ngen;
using namespace ngen::region;
using namespace std::chrono_literals;

TEST_CASE("only complete flight pairs advance the announced regional clock", "[region][cadence]") {
    for (const auto scale : {Scale::full, Scale::half, Scale::quarter}) {
        Clock clock(scale);
        const auto second = scale == Scale::full ? 1s : scale == Scale::half ? 2s : 4s;
        for (unsigned i = 1; i <= 90; ++i) {
            const auto due = std::chrono::ceil<Clock::Elapsed>(
                std::chrono::duration<std::int64_t, std::ratio<1, 30>>(second.count() * i));
            REQUIRE(clock.begin(due - 1ns) == Result<bool>{false});
            REQUIRE(clock.begin(due) == Result<bool>{true});
            REQUIRE(clock.published().flight == Tick{2ULL * (i - 1)});
            REQUIRE(clock.finish(due + 1ms) == Result<Time>{Time{{2ULL * i}, scale}});
        }
    }
}

TEST_CASE("a region cannot spend unfinished or repeated wall samples", "[region][order]") {
    Clock clock;
    CHECK(clock.finish(0ns) == Result<Time>{Error::order});
    CHECK(clock.begin(-1ns) == Result<bool>{Error::order});
    REQUIRE(clock.begin(30ms) == Result<bool>{false});
    CHECK(clock.begin(29ms) == Result<bool>{Error::order});
    REQUIRE(clock.begin(34ms) == Result<bool>{true});
    CHECK(clock.begin(35ms) == Result<bool>{Error::busy});
    CHECK(clock.finish(33ms) == Result<Time>{Error::order});
    CHECK(clock.published() == Time{});
    CHECK(clock.finish(39ms) == Result<Time>{Time{{2}, Scale::full}});
    CHECK(clock.finish(39ms) == Result<Time>{Error::order});
    CHECK(clock.begin(38ms) == Result<bool>{Error::order});
    CHECK(clock.published().flight == Tick{2});
    Clock bad(std::bit_cast<Scale>(std::uint8_t{3}));
    CHECK(bad.begin(1s) == Result<bool>{Error::invalid});
}

TEST_CASE("a long pause neither fast-forwards nor leaves a catch-up burst", "[region][pause]") {
    Clock clock;
    REQUIRE(clock.begin(24h) == Result<bool>{true});
    REQUIRE(clock.finish(24h) == Result<Time>{Time{{2}, Scale::full}});
    REQUIRE(clock.begin(24h) == Result<bool>{false});
    CHECK(clock.begin(24h + 33ms) == Result<bool>{false});
    REQUIRE(clock.begin(Clock::Elapsed::max()) == Result<bool>{true});
    REQUIRE(clock.finish(Clock::Elapsed::max()) == Result<Time>{Time{{4}, Scale::full}});
    CHECK(clock.begin(Clock::Elapsed::max()) == Result<bool>{false});
}

struct Load {
    Clock clock;
    Clock::Elapsed start{};
    Time window(Clock::Elapsed work) {
        const auto previous = clock.published();
        for (unsigned step = 1; step <= 30; ++step) {
            start += 150ms;
            REQUIRE(clock.begin(start) == Result<bool>{true});
            const auto stamp = std::get<Time>(clock.finish(start + work));
            REQUIRE(stamp.flight == Tick{previous.flight.value + 2ULL * step});
            if (step != 30)
                REQUIRE(stamp.scale == previous.scale);
        }
        start += work; // Origin for the next window is the last completion.
        return clock.published();
    }
};

TEST_CASE_METHOD(Load, "slowdown needs two consecutive overloaded simulation seconds",
                 "[region][load]") {
    CHECK(window(26ms).scale == Scale::full);
    CHECK(window(25ms).scale == Scale::full);
    CHECK(window(26ms).scale == Scale::full);
    REQUIRE(window(26ms).scale == Scale::half);
    CHECK(clock.begin(start + 66ms) == Result<bool>{false});
    CHECK(window(50ms).scale == Scale::half);
    CHECK(window(51ms).scale == Scale::half);
    REQUIRE(window(51ms).scale == Scale::quarter);
    CHECK(window(140ms).scale == Scale::quarter);
    CHECK(window(140ms).scale == Scale::quarter);
}

TEST_CASE_METHOD(Load, "a new interval starts at publication, not the prior step's start",
                 "[region][transition]") {
    window(100ms);
    REQUIRE(window(100ms).scale == Scale::half);
    SECTION("slowdown") {
        REQUIRE(clock.begin(start + 66666666ns) == Result<bool>{false});
        REQUIRE(clock.begin(start + 66666667ns) == Result<bool>{true});
    }
    SECTION("recovery") {
        for (int i = 0; i < 4; ++i)
            window(20ms);
        REQUIRE(clock.published().scale == Scale::full);
        REQUIRE(clock.begin(start + 33333333ns) == Result<bool>{false});
        REQUIRE(clock.begin(start + 33333334ns) == Result<bool>{true});
    }
}

TEST_CASE_METHOD(Load, "recovery measures sustained headroom at the faster rate",
                 "[region][recover]") {
    for (unsigned i = 0; i < 4; ++i)
        window(60ms);
    REQUIRE(clock.published().scale == Scale::quarter);
    for (unsigned i = 0; i < 3; ++i)
        CHECK(window(40ms).scale == Scale::quarter);
    CHECK(window(41ms).scale == Scale::quarter);
    for (unsigned i = 0; i < 3; ++i)
        CHECK(window(40ms).scale == Scale::quarter);
    REQUIRE(window(40ms).scale == Scale::half);
    for (unsigned i = 0; i < 4; ++i)
        CHECK(window(21ms).scale == Scale::half);
    for (unsigned i = 0; i < 3; ++i)
        CHECK(window(20ms).scale == Scale::half);
    CHECK(window(20ms).scale == Scale::full);
}

TEST_CASE("client playback interpolates only confirmed adjacent frames at the announced scale",
          "[region][playback]") {
    Playback view;
    const Time initial{{118}, Scale::full}, first{{120}, Scale::half},
        second{{240}, Scale::quarter};
    const Result<std::monostate> accepted{};
    REQUIRE(view.receive(initial, 1s) == accepted);
    REQUIRE(view.receive(first, 1040ms) == accepted);
    CHECK(view.sample(1040ms) == Result<Blend>{Blend{{118}, first, 0.0}});
    CHECK(view.sample(1090ms) == Result<Blend>{Blend{{118}, first, .75}});
    const Time gap{{238}, Scale::half};
    REQUIRE(view.receive(gap, 5s) == accepted);
    CHECK(view.sample(5s) == Result<Blend>{Blend{{238}, gap, 1.0}});
    REQUIRE(view.receive(second, 5070ms) == accepted);
    CHECK(view.sample(5120ms) == Result<Blend>{Blend{{238}, second, .375}});
    CHECK(view.sample(6s) == Result<Blend>{Blend{{238}, second, 1.0}});
}

TEST_CASE("stale or malformed announcements cannot rewind client time", "[region][stale]") {
    Playback view;
    CHECK(view.sample(0ns) == Result<Blend>{Error::busy});
    const Time stamp{{2}, Scale::quarter};
    const Result<std::monostate> accepted{};
    REQUIRE(view.receive(stamp, 4ms) == accepted);
    CHECK(view.sample(5ms) == Result<Blend>{Blend{{2}, stamp, 1.0}});
    CHECK(view.receive({{4}, Scale::full}, 4ms) == Result<std::monostate>{Error::order});
    CHECK(view.receive({{0}, Scale::full}, 6ms) == Result<std::monostate>{Error::stale});
    CHECK(view.receive({{2}, Scale::half}, 7ms) == Result<std::monostate>{Error::stale});
    CHECK(view.receive({{3}, Scale::half}, 8ms) == Result<std::monostate>{Error::invalid});
    CHECK(view.receive({{4}, std::bit_cast<Scale>(std::uint8_t{0})}, 9ms) ==
          Result<std::monostate>{Error::invalid});
    CHECK(view.receive({{4}, Scale::half}, 9ms) == Result<std::monostate>{Error::invalid});
    CHECK(view.receive({{4}, Scale::full}, 9ms) == Result<std::monostate>{Error::invalid});
    CHECK(view.receive({{60}, Scale::full}, 9ms) == Result<std::monostate>{Error::invalid});
    const Time next{{4}, Scale::quarter};
    REQUIRE(view.receive(next, 10ms) == accepted);
    CHECK(view.sample(9ms) == Result<Blend>{Error::order});
    CHECK(view.sample(110ms) == Result<Blend>{Blend{{2}, next, .75}});
    CHECK(view.sample(Clock::Elapsed::max()) == Result<Blend>{Blend{{2}, next, 1.0}});
}

TEST_CASE("playback rejects early reversals even across missing announcements", "[region][dwell]") {
    Playback view;
    const Result<std::monostate> accepted{}, rejected = Error::invalid;
    REQUIRE(view.receive({{118}, Scale::full}, 1ms) == accepted);
    for (unsigned tick = 120; tick < 180; tick += 2)
        REQUIRE(view.receive({{tick}, Scale::half}, tick * 1ms) == accepted);
    CHECK(view.receive({{180}, Scale::full}, 180ms) == rejected);
    CHECK(std::get<Blend>(view.sample(181ms)).to == Time{{178}, Scale::half});
    REQUIRE(view.receive({{180}, Scale::half}, 182ms) == accepted);
    CHECK(view.receive({{358}, Scale::full}, 358ms) == rejected);
    REQUIRE(view.receive({{360}, Scale::full}, 360ms) == accepted);
    CHECK(view.receive({{540}, Scale::quarter}, 540ms) == rejected);
    REQUIRE(view.receive({{600}, Scale::quarter}, 600ms) == accepted);
    CHECK(view.receive({{1020}, Scale::full}, 1020ms) == rejected);
    CHECK(view.receive({{1080}, Scale::full}, 1080ms) == accepted);
}
} // namespace
