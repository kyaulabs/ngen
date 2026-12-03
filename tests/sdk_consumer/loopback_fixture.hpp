#pragma once
#include "net/transport/session.hpp"
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <ctime>
#include <netinet/in.h>
#include <openssl/evp.h>
#include <poll.h>
#include <signal.h>
#include <stdexcept>
#include <steam/isteamnetworkingutils.h>
#include <string_view>
#include <sys/prctl.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>
#include <utility>
#include <vector>

namespace ngen::test::loopback {
using namespace std::chrono_literals;
using Bytes = std::vector<unsigned char>;
using Key = std::unique_ptr<EVP_PKEY, decltype(&EVP_PKEY_free)>;
using Digest = std::unique_ptr<EVP_MD_CTX, decltype(&EVP_MD_CTX_free)>;

inline void check(bool condition, const char *message) {
    if (!condition)
        throw std::runtime_error(message);
}

inline Key ephemeral_key() {
    Key key(EVP_PKEY_Q_keygen(nullptr, nullptr, "ED25519"), EVP_PKEY_free);
    check(static_cast<bool>(key), "fixture key generation failed");
    return key;
}

inline std::array<unsigned char, 32> public_key(const Key &key) {
    std::array<unsigned char, 32> raw{};
    auto size = raw.size();
    check(EVP_PKEY_get_raw_public_key(key.get(), raw.data(), &size) == 1 && size == raw.size(),
          "fixture public key extraction failed");
    return raw;
}

inline std::array<unsigned char, 9> identity_bytes(bool server, std::uint64_t id) {
    std::array<unsigned char, 9> identity{};
    identity[0] = server ? 1 : 2;
    for (std::size_t i = 0; i < 8; ++i)
        identity[i + 1] = static_cast<unsigned char>(id >> (8 * i));
    return identity;
}

// Test issuer only: GNS v1.6.1 certs.proto fields for an ephemeral local root.
// Production consumes opaque credentials via the native verifier.
inline void integer(Bytes &out, std::uint64_t value) {
    while (value >= 128) {
        out.push_back(static_cast<unsigned char>((value & 127U) | 128U));
        value >>= 7U;
    }
    out.push_back(static_cast<unsigned char>(value));
}

template <unsigned char Field> void fixed32(Bytes &out, std::uint32_t number) {
    out.push_back(Field);
    for (unsigned i = 0; i < 4; ++i)
        out.push_back(static_cast<unsigned char>(number >> (8U * i)));
}

inline void bytes(Bytes &out, unsigned char field, std::span<const unsigned char> data) {
    out.push_back(field);
    integer(out, data.size());
    out.insert(out.end(), data.begin(), data.end());
}

struct Lifetime {
    std::uint32_t created, expires;
};
inline Bytes issue(const Key &ca, std::span<const unsigned char> request, bool server,
                   std::uint64_t id, Lifetime lifetime) {
    constexpr std::array<unsigned char, 6> prefix{10, 36, 8, 1, 18, 32};
    check(request.size() == prefix.size() + 32 &&
              std::ranges::equal(request.first(prefix.size()), prefix),
          "unexpected fixture certificate request");
    SteamNetworkingIdentity native{};
    const auto identity = identity_bytes(server, id);
    check(native.SetGenericBytes(identity.data(), identity.size()), "fixture identity invalid");
    std::array<char, SteamNetworkingIdentity::k_cchMaxString> text{};
    native.ToString(text.data(), text.size());
    const std::string_view identity_string(text.data());
    Bytes body{8, 1}; // ED25519
    bytes(body, 18, request.subspan(prefix.size()));
    fixed32<69>(body, lifetime.created);
    fixed32<77>(body, lifetime.expires);
    body.push_back(80);
    integer(body, net::application_id);
    bytes(
        body, 98,
        {reinterpret_cast<const unsigned char *>(identity_string.data()), identity_string.size()});
    std::array<unsigned char, 64> signature{};
    auto size = signature.size();
    Digest signing(EVP_MD_CTX_new(), EVP_MD_CTX_free);
    check(signing && EVP_DigestSignInit(signing.get(), nullptr, nullptr, nullptr, ca.get()) == 1 &&
              EVP_DigestSign(signing.get(), signature.data(), &size, body.data(), body.size()) ==
                  1 &&
              size == signature.size(),
          "fixture certificate signature failed");
    const auto root = public_key(ca);
    std::array<unsigned char, 32> hash{};
    unsigned int hash_size{};
    check(EVP_Digest(root.data(), root.size(), hash.data(), &hash_size, EVP_sha256(), nullptr) ==
                  1 &&
              hash_size == hash.size(),
          "fixture root fingerprint failed");
    Bytes leaf;
    bytes(leaf, 34, body);
    leaf.push_back(41);
    leaf.insert(leaf.end(), hash.begin(), hash.begin() + 8);
    bytes(leaf, 50, signature);
    return leaf;
}

struct Fixture {
    const Key ca{ephemeral_key()};
    net::Credentials credential(bool server, std::uint64_t id, int lifetime = 120) const {
        return {public_key(ca), [this, server, id, lifetime](auto request, auto output) {
                    const auto now = std::time(nullptr);
                    check(now > 120 && std::in_range<std::uint32_t>(now + lifetime),
                          "fixture clock out of range");
                    const auto leaf = issue(ca, request, server, id,
                                            {static_cast<std::uint32_t>(now - 5),
                                             static_cast<std::uint32_t>(now + lifetime)});
                    check(leaf.size() <= output.size(), "leaf did not fit the fixture buffer");
                    std::ranges::copy(leaf, output.begin());
                    return leaf.size();
                }};
    }
};

inline std::uint16_t free_port() {
    const int probe = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    check(probe >= 0, "UDP probe socket failed");
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    socklen_t length = sizeof(addr);
    const bool found = bind(probe, reinterpret_cast<sockaddr *>(&addr), length) == 0 &&
                       getsockname(probe, reinterpret_cast<sockaddr *>(&addr), &length) == 0;
    close(probe);
    check(found && addr.sin_port != 0, "isolated loopback port probe failed");
    return ntohs(addr.sin_port);
}

template <class T> bool send_value(int fd, const T &value) {
    return send(fd, &value, sizeof(value), MSG_NOSIGNAL) == static_cast<ssize_t>(sizeof(value));
}

template <class T> T receive_value(int fd) {
    pollfd ready{fd, POLLIN, 0};
    check(poll(&ready, 1, 5000) == 1 && (static_cast<unsigned>(ready.revents) & POLLIN),
          "fixture child failed to report");
    T value{};
    check(recv(fd, &value, sizeof(value), 0) == static_cast<ssize_t>(sizeof(value)),
          "fixture child sent an invalid report");
    return value;
}

inline bool control_ready(int fd) {
    pollfd ready{fd, POLLIN, 0};
    return poll(&ready, 1, 0) != 0;
}

struct Child {
    pid_t process{-1};
    int channel{-1};
    template <class F> explicit Child(F function) {
        std::array<int, 2> pair{};
        check(socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, pair.data()) == 0,
              "fixture control channel failed");
        const auto parent = getpid();
        process = fork();
        if (process == 0) {
            if (prctl(PR_SET_PDEATHSIG, SIGKILL, 0UL, 0UL, 0UL) != 0 || getppid() != parent)
                _exit(1);
            close(pair[0]);
            int status = 0;
            try {
                function(pair[1]);
            } catch (const std::exception &error) {
                std::fprintf(stderr, "Session fixture child: %s\n", error.what());
                status = 1;
            }
            close(pair[1]);
            _exit(status);
        }
        close(pair[1]);
        channel = pair[0];
        if (process < 0) {
            close(channel);
            throw std::runtime_error("fixture process creation failed");
        }
    }
    ~Child() {
        if (process != -1) {
            kill(process, SIGKILL);
            waitpid(process, nullptr, 0);
        }
        if (channel != -1)
            close(channel);
    }
    Child(const Child &) = delete;
    Child &operator=(const Child &) = delete;
    void finish() {
        check(send_value(channel, 'q'), "fixture child stopped unexpectedly");
        const auto end = std::chrono::steady_clock::now() + 5s;
        while (std::chrono::steady_clock::now() < end) {
            int status{};
            if (waitpid(process, &status, WNOHANG) == process) {
                process = -1;
                check(WIFEXITED(status) && WEXITSTATUS(status) == 0, "fixture child failed");
                return;
            }
            std::this_thread::sleep_for(2ms);
        }
        throw std::runtime_error("fixture child did not shut down");
    }
};
} // namespace ngen::test::loopback
