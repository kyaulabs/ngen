#pragma once
#include "net/transport/session.hpp"
#include <steam/isteamnetworkingutils.h>

namespace ngen::net::detail {
inline constexpr std::size_t identity_size = 9;
inline SteamNetworkingIdentity identity(EndpointRole role, std::uint64_t id) {
    std::array<unsigned char, identity_size> binary{};
    binary[0] = static_cast<unsigned char>(role);
    for (std::size_t i = 0; i < 8; ++i)
        binary[i + 1] = static_cast<unsigned char>(id >> (8 * i));
    SteamNetworkingIdentity result{};
    result.SetGenericBytes(binary.data(), binary.size());
    return result;
}
} // namespace ngen::net::detail
