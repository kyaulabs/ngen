#pragma once
#include "local_process.hpp"
#include <algorithm>
#include <cstdlib>
#include <fcntl.h>
#include <net/dev/issuer.hpp>
#include <string_view>
#include <utility>

namespace ngen::test::loopback {
namespace dev = net::dev;

template <class T> T value(Result<T> result, const char *message) {
    if (auto *ok = std::get_if<T>(&result))
        return std::move(*ok);
    throw std::runtime_error(message);
}

template <std::size_t Capacity> struct PublicBytes {
    std::array<unsigned char, Capacity> bytes{};
    std::size_t size{};
};
using Request = PublicBytes<dev::Issuer::request_capacity>;
using Leaf = PublicBytes<dev::Issuer::leaf_capacity>;

inline net::Credentials receive_credentials(int fd) {
    const auto root = receive_value<std::array<unsigned char, 32>>(fd);
    return {root, [fd](std::span<const unsigned char> request, std::span<unsigned char> output) {
                Request packet;
                check(request.size() <= packet.bytes.size(), "public request exceeds IPC budget");
                packet.size = request.size();
                std::ranges::copy(request, packet.bytes.begin());
                check(send_value(fd, packet), "could not submit public request");
                const auto leaf = receive_value<Leaf>(fd);
                check(leaf.size && leaf.size <= leaf.bytes.size() && leaf.size <= output.size(),
                      "launcher did not issue a bounded leaf");
                std::ranges::copy(std::span{leaf.bytes}.first(leaf.size), output.begin());
                return leaf.size;
            }};
}

inline void sign_request(const dev::Issuer &issuer, int fd, dev::Subject subject,
                         std::chrono::seconds lifetime) {
    const auto request = receive_value<Request>(fd);
    check(request.size <= request.bytes.size(), "launcher received an oversized request");
    Leaf reply;
    reply.size = value(
        issuer.issue(subject, std::span{request.bytes}.first(request.size), reply.bytes, lifetime),
        "issuer rejected authorized request");
    check(send_value(fd, reply), "could not return the signed leaf");
}

inline std::unique_ptr<net::Client> connect_client(const net::Credentials &credentials,
                                                   std::uint16_t port) {
    auto client = value(net::Client::connect(credentials, port, 4), "client creation failed");
    const auto end = std::chrono::steady_clock::now() + 3s;
    while (std::chrono::steady_clock::now() < end) {
        const auto status = client->poll();
        if (status == net::ClientStatus::admitted)
            return client;
        check(status == net::ClientStatus::pending, "client was refused");
        std::this_thread::sleep_for(2ms);
    }
    throw std::runtime_error("client admission timed out");
}

template <class T, class Decode> T receive(net::Client &client, Decode decode) {
    std::array<unsigned char, net::payload_capacity> bytes{};
    const auto end = std::chrono::steady_clock::now() + 3s;
    while (std::chrono::steady_clock::now() < end) {
        const auto count = value(client.receive(bytes), "client receive failed");
        if (count)
            return value<T>(decode(std::span{bytes}.first(count)), "reply decode failed");
        std::this_thread::sleep_for(2ms);
    }
    throw std::runtime_error("authoritative reply timed out");
}

inline void save(int directory, std::span<const unsigned char> bytes) {
    const int file = openat(directory, "pilot", O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
    check(file >= 0, "checkpoint creation failed");
    const bool written =
        write(file, bytes.data(), bytes.size()) == static_cast<ssize_t>(bytes.size()) &&
        fsync(file) == 0;
    check(close(file) == 0 && written && fsync(directory) == 0, "checkpoint not durable");
}

template <class Checkpoint> Checkpoint load(int directory) {
    const int file = openat(directory, "pilot", O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    check(file >= 0, "checkpoint missing");
    Checkpoint bytes{};
    unsigned char extra{};
    const bool complete =
        read(file, bytes.data(), bytes.size()) == static_cast<ssize_t>(bytes.size()) &&
        read(file, &extra, 1) == 0;
    check(close(file) == 0 && complete, "incomplete or oversized checkpoint");
    return bytes;
}

struct Endpoint {
    int channel;
    std::uint16_t port;
};

// Clients inherit no directory descriptor. This is not a same-UID sandbox.
// Reap the old server before provisioning its replacement.
template <class Host> void restart_servers(Endpoint endpoint, Host host) {
    char path[] = "maintenance-XXXXXX";
    check(mkdtemp(path) != nullptr, "private checkpoint directory failed");
    const int directory = open(path, O_DIRECTORY | O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    check(directory >= 0, "checkpoint directory unavailable");
    Child source([&](int) { host(directory, endpoint, false); });
    source.join(18s);
    check(send_value(endpoint.channel, 'x'), "could not report server exit");
    Child restarted([&](int) { host(directory, endpoint, true); });
    restarted.join(8s);
    check(unlinkat(directory, "pilot", 0) == 0 && close(directory) == 0 && rmdir(path) == 0,
          "checkpoint cleanup failed");
}

// Optional external rehearsal, not part of the SDK protocol.
inline void barrier(const char *message) {
    std::puts(message);
    std::fflush(stdout);
    pollfd ready{STDIN_FILENO, POLLIN, 0};
    std::array<char, 3> answer{};
    check(poll(&ready, 1, 4000) == 1 && read(STDIN_FILENO, answer.data(), answer.size()) == 3 &&
              std::string_view{answer.data(), answer.size()} == "ok\n",
          "maintenance barrier refused");
}

inline void detach_barrier() {
    const int sink = open("/dev/null", O_RDWR | O_CLOEXEC);
    check(sink > STDERR_FILENO && dup2(sink, STDIN_FILENO) == STDIN_FILENO &&
              dup2(sink, STDOUT_FILENO) == STDOUT_FILENO && close(sink) == 0,
          "could not isolate maintenance pipes");
}
} // namespace ngen::test::loopback
