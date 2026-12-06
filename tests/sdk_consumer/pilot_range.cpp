#include <iomanip>
#include <iostream>
#include <net/pilot_session.hpp>
#include <stdexcept>
#include <utility>

namespace {
using namespace ngen;
namespace pilot = net::pilot;

void check(bool condition, const char *message) {
    if (!condition)
        throw std::runtime_error(message);
}

template <class T> T value(Result<T> result, const char *message) {
    if (auto *ok = std::get_if<T>(&result))
        return std::move(*ok);
    throw std::runtime_error(message);
}
} // namespace

int main() try {
    // Post-admission SDK contract. No sockets, acks or pending replay required.
    constexpr net::Peer peer{7, 1};
    auto authority = value(net::PilotAuthority::open({7, 42}), "open authority");
    auto prediction =
        value(net::PilotPrediction::open(value(authority->grant(peer), "grant pilot")),
              "open initial prediction");
    constexpr unsigned steps = 12'000;
    bool crossed{};
    for (unsigned i = 1; i <= steps; ++i) {
        const auto input = value(prediction->predict({{1, 0, 0}, {}, false}), "predict thrust");
        const auto frame = value(pilot::encode(input), "encode thrust");
        check(!authority->submit(peer, frame), "authority refused legal next-tick thrust");
        const auto step = value(authority->step(), "step authority");
        check(step.snapshot && step.receipt && step.receipt->verdict == pilot::Verdict::applied &&
                  step.receipt->sequence == input.sequence,
              "authority did not apply and publish the input");
        if (i % 6)
            continue;
        const auto wire = value(pilot::encode(*step.snapshot), "encode authority snapshot");
        const auto state = value(pilot::decode_snapshot(wire), "decode authority snapshot");
        const auto corrected = prediction->reconcile(state);
        if (const auto *error = std::get_if<Error>(&corrected)) {
            const auto reseeded = net::PilotPrediction::open(state);
            const auto *seed_error = std::get_if<Error>(&reseeded);
            std::cerr << std::setprecision(17) << "completed=" << i << " tick=" << state.tick.value
                      << " x_m=" << state.position_metres[0] << " vx_mps=" << state.velocity_mps[0]
                      << " wire=1 reconcile_error=" << static_cast<int>(*error)
                      << " reopen_error=" << (seed_error ? static_cast<int>(*seed_error) : -1)
                      << '\n';
            return 1;
        }
        const auto &correction = std::get<net::Correction>(corrected);
        check(correction.replayed == 0 && correction.retired == 6 &&
                  prediction->predicted() == state,
              "reconciliation changed state or replayed completed ticks");
        if ((!crossed && state.position_metres[0] > 8192) || i == steps) {
            const auto fresh = value(net::PilotPrediction::open(state), "reopen from distant pose");
            check(fresh->predicted() == state, "reseed clipped or otherwise changed the pose");
            crossed = true;
        }
    }
    const auto final = prediction->predicted();
    check(crossed && final.position_metres[0] > 19'000 && final.velocity_mps[0] == 100,
          "sustained thrust did not continue through the old envelope");
    auto edge = final;
    edge.position_metres = {-1'000'000, 1'000'000, -1'000'000};
    auto edge_prediction = value(net::PilotPrediction::open(edge), "seed exact domain edge");
    check(edge_prediction->predicted() == edge, "native seed changed the edge pose");
    auto outside = edge;
    ++outside.tick.value;
    outside.position_metres[2] -= 1;
    check(std::holds_alternative<pilot::SnapshotWire>(pilot::encode(outside)),
          "native limit changed the v1 wire codec");
    const auto rejected_open = net::PilotPrediction::open(outside);
    check(std::holds_alternative<Error>(rejected_open) &&
              std::get<Error>(rejected_open) == Error::invalid,
          "open accepted an out-of-domain pose");
    const auto rejected_correction = edge_prediction->reconcile(outside);
    check(std::holds_alternative<Error>(rejected_correction) &&
              std::get<Error>(rejected_correction) == Error::invalid &&
              edge_prediction->predicted() == edge,
          "out-of-domain correction was accepted or mutated prediction");
    std::cout << "completed=" << steps << " tick=" << final.tick.value
              << " x_m=" << final.position_metres[0] << " vx_mps=" << final.velocity_mps[0] << '\n';
} catch (const std::exception &error) {
    std::cerr << "Installed pilot range: " << error.what() << '\n';
    return 1;
}
