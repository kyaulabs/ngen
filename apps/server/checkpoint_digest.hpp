#pragma once
#include <array>
#include <openssl/evp.h>
#include <span>

namespace ngen::server::detail {
using Digest = std::array<unsigned char, 32>;

inline bool checksum(std::span<const unsigned char> bytes, Digest &digest) {
    unsigned size{};
    return EVP_Digest(bytes.data(), bytes.size(), digest.data(), &size, EVP_sha256(), nullptr) ==
               1 &&
           size == digest.size();
}
} // namespace ngen::server::detail
