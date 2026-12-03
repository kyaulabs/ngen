#include "net/dev/issuer.hpp"
#include <algorithm>
#include <catch2/catch_test_macros.hpp>

using namespace std::chrono_literals;
using namespace ngen;
using net::EndpointRole;
using net::dev::Issuer;
using net::dev::Subject;

namespace {
constexpr Subject listener{EndpointRole::server, 4}, client{EndpointRole::client, 7};
constexpr std::array approved{listener, client};

// Public-only envelope from the pinned CMsgSteamDatagramCertificateRequest.
constexpr std::array<unsigned char, 38> request{10, 36, 8, 1, 18, 32, 1};
} // namespace

TEST_CASE("the launcher fixes the authorized role and identity before signing") {
    auto grant = approved;
    auto issuer = std::get<std::unique_ptr<Issuer>>(Issuer::create(grant));
    grant[1] = {EndpointRole::client, 8};
    std::array<unsigned char, 512> leaf{};
    CHECK(issuer->issue(grant[1], request, leaf) == Result<std::size_t>{Error::invalid});
    CHECK(issuer->issue({EndpointRole::server, 7}, request, leaf) ==
          Result<std::size_t>{Error::invalid});
    CHECK(issuer->issue({EndpointRole::client, 4}, request, leaf) ==
          Result<std::size_t>{Error::invalid});
    CHECK(leaf == std::array<unsigned char, 512>{});
    const auto size = issuer->issue(client, request, leaf);
    REQUIRE(std::holds_alternative<std::size_t>(size));
    CHECK(std::get<std::size_t>(size) > 64);
    CHECK(issuer->root_public_key() != std::array<unsigned char, 32>{});
}

TEST_CASE("the issuer refuses ambiguous grants, oversized lifetimes and noncanonical requests") {
    CHECK(std::get<Error>(Issuer::create({})) == Error::invalid);
    constexpr std::array duplicate{listener, client, client};
    constexpr std::array two_servers{listener, Subject{EndpointRole::server, 8}};
    constexpr std::array invalid{Subject{EndpointRole::invalid, 9}};
    constexpr std::array zero_id{Subject{EndpointRole::client, 0}};
    CHECK(std::get<Error>(Issuer::create(duplicate)) == Error::invalid);
    CHECK(std::get<Error>(Issuer::create(two_servers)) == Error::invalid);
    CHECK(std::get<Error>(Issuer::create(invalid)) == Error::invalid);
    CHECK(std::get<Error>(Issuer::create(zero_id)) == Error::invalid);
    constexpr std::array<Subject, Issuer::maximum_subjects + 1> too_many{};
    CHECK(std::get<Error>(Issuer::create(too_many)) == Error::capacity);

    auto issuer = std::get<std::unique_ptr<Issuer>>(Issuer::create(approved));
    std::array<unsigned char, Issuer::leaf_capacity> leaf{};
    CHECK(issuer->issue(listener, request, leaf, 0s) == Result<std::size_t>{Error::invalid});
    CHECK(issuer->issue(listener, request, leaf, -1s) == Result<std::size_t>{Error::invalid});
    CHECK(issuer->issue(listener, request, leaf, 301s) == Result<std::size_t>{Error::invalid});
    for (std::size_t n = 0; n < request.size(); ++n)
        CHECK(issuer->issue(listener, std::span{request}.first(n), leaf) ==
              Result<std::size_t>{Error::invalid});
    auto malformed = request;
    malformed[3] = 2;
    CHECK(issuer->issue(listener, malformed, leaf) == Result<std::size_t>{Error::invalid});
    malformed = request;
    malformed[6] = 0;
    CHECK(issuer->issue(listener, malformed, leaf) == Result<std::size_t>{Error::invalid});
    std::array<unsigned char, request.size() + 1> extended{};
    std::ranges::copy(request, extended.begin());
    CHECK(issuer->issue(listener, extended, leaf) == Result<std::size_t>{Error::invalid});
    CHECK(issuer->issue(listener, request, std::span{leaf}.first(16)) ==
          Result<std::size_t>{Error::capacity});
    CHECK(leaf == std::array<unsigned char, Issuer::leaf_capacity>{});
    CHECK(std::holds_alternative<std::size_t>(issuer->issue(listener, request, leaf, 300s)));
}
