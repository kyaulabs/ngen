#include "net/protocol/pilot.hpp"
#include <algorithm>
#include <catch2/catch_test_macros.hpp>
#include <random>

using namespace ngen;
namespace pilot = ngen::net::pilot;

TEST_CASE("direct pilot input has an exact versioned little-endian representation") {
    constexpr pilot::Input intent{{0x0403, 0x0102, 7}, Tick{3},         9,
                                  {.5F, -1.F, 0.F},    {0.F, 1.F, 0.F}, true};
    constexpr pilot::InputWire fixture{0x40, 1, 1, 0, // tag, version, brake, reserved
                                       3,    4, 0, 0,    0, 0, 0,    0, // authority instance
                                       2,    1, 0, 0,    0, 0, 0,    0, // lease version
                                       7,    0, 0, 0,    0, 0, 0,    0, // vessel
                                       3,    0, 0, 0,    0, 0, 0,    0, // target tick
                                       9,    0, 0, 0,    0, 0, 0,    0, // sequence
                                       0,    0, 0, 0x3f, 0, 0, 0x80, 0xbf, 0, 0, 0, 0,  // thrust
                                       0,    0, 0, 0,    0, 0, 0x80, 0x3f, 0, 0, 0, 0}; // rotation
    REQUIRE(pilot::encode(intent) == Result<pilot::InputWire>{fixture});
    CHECK(pilot::decode_input(fixture) == Result<pilot::Input>{intent});
}

TEST_CASE("authority replies round trip as exact versioned frames") {
    const pilot::Snapshot state{{1, 17, 42},         Tick{800},    71,        123,          9,
                                {-.25, .125, 16.75}, {0, 0, 0, 1}, {1, 0, 0}, {0, .125F, 0}};
    const auto frame = std::get<pilot::SnapshotWire>(pilot::encode(state));
    CHECK(frame[0] == 0x41);
    CHECK(frame[1] == 1);
    CHECK(pilot::decode_snapshot(frame) == Result<pilot::Snapshot>{state});
    CHECK(pilot::decode_input(frame) == Result<pilot::Input>{Error::invalid});
    for (std::size_t n = 0; n < frame.size(); ++n)
        CHECK(pilot::decode_snapshot(std::span{frame}.first(n)) ==
              Result<pilot::Snapshot>{Error::invalid});
    auto invalid = frame;
    invalid[2] = 1;
    CHECK(pilot::decode_snapshot(invalid) == Result<pilot::Snapshot>{Error::invalid});
    constexpr pilot::Receipt receipt{Tick{800}, 71, pilot::Verdict::applied};
    auto wire = pilot::encode(receipt);
    CHECK(wire[0] == 0x42);
    CHECK(wire[1] == 1);
    CHECK(pilot::decode_receipt(wire) == Result<pilot::Receipt>{receipt});
    wire[2] = 255;
    CHECK(pilot::decode_receipt(wire) == Result<pilot::Receipt>{Error::invalid});
    CHECK(pilot::decode_input(wire) == Result<pilot::Input>{Error::invalid});
}

TEST_CASE("pilot codec rejects malformed lengths, tags, IDs and non-finite axes") {
    const pilot::Input input{{7, 1, 2}, Tick{3}, 4, {.25F, 0, 0}, {}, false};
    const auto good = std::get<pilot::InputWire>(pilot::encode(input));
    const auto denied = Result<pilot::Input>{Error::invalid};
    for (std::size_t size = 0; size < good.size(); ++size)
        CHECK(pilot::decode_input(std::span{good}.first(size)) == denied);
    std::array<unsigned char, good.size() + 1> extended{};
    std::ranges::copy(good, extended.begin());
    CHECK(pilot::decode_input(extended) == denied);
    for (std::size_t offset = 0; offset < 4; ++offset) {
        auto frame = good;
        frame[offset] = 255;
        CHECK(pilot::decode_input(frame) == denied);
    }
    for (std::size_t offset = 4; offset < 44; offset += 8) {
        auto frame = good;
        std::ranges::fill(std::span{frame}.subspan(offset, 8), 0);
        CHECK(pilot::decode_input(frame) == denied);
    }
    constexpr std::array nonfinite{0x7fc00000U, 0xff800000U, 0x7f800000U, 0x40000000U};
    for (std::size_t offset = 44; offset < good.size(); offset += 4) {
        for (const auto bits : nonfinite) {
            auto frame = good;
            for (std::size_t i = 0; i < 4; ++i)
                frame[offset + i] = static_cast<unsigned char>(bits >> (8U * i));
            CHECK(pilot::decode_input(frame) == denied);
        }
    }

    // NOLINTNEXTLINE(bugprone-random-generator-seed) reproducible mutation corpus
    std::mt19937 random(20261202U);
    for (unsigned trial = 0; trial < 4096; ++trial) {
        auto frame = good;
        const auto index = random() % frame.size();
        frame[index] = static_cast<unsigned char>(random());
        const auto result = pilot::decode_input(frame);
        if (const auto *decoded = std::get_if<pilot::Input>(&result))
            CHECK(pilot::encode(*decoded) == Result<pilot::InputWire>{frame});
        else
            CHECK(result == denied);
    }
}
