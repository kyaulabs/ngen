#pragma once
#include "local_process.hpp"
#include <algorithm>
#include <cerrno>
#include <cstdlib>
#include <fcntl.h>
#include <net/dev/issuer.hpp>
#include <optional>
#include <string_view>
#include <sys/stat.h>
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
                                                   std::uint16_t port, std::uint64_t server = 4) {
    auto client = value(net::Client::connect(credentials, port, server), "client creation failed");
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

template <class Checkpoint> std::optional<Checkpoint> read_checkpoint(int directory) {
    const int file = openat(directory, "pilot", O_RDONLY | O_NONBLOCK | O_NOFOLLOW | O_CLOEXEC);
    if (file < 0) {
        if (errno == ENOENT)
            return {};
        throw std::runtime_error("checkpoint unavailable");
    }
    Checkpoint bytes{};
    struct stat info = {};
    const bool complete =
        fstat(file, &info) == 0 && S_ISREG(info.st_mode) && info.st_uid == geteuid() &&
        info.st_nlink == 1 && (info.st_mode & 0777U) == 0600U &&
        info.st_size == static_cast<off_t>(bytes.size()) &&
        read(file, bytes.data(), bytes.size()) == static_cast<ssize_t>(bytes.size());
    check(close(file) == 0 && complete, "invalid or incomplete checkpoint");
    return bytes;
}

template <class Checkpoint> Checkpoint load(int directory) {
    const auto saved = read_checkpoint<Checkpoint>(directory);
    if (!saved)
        throw std::runtime_error("checkpoint missing");
    return *saved;
}

struct Unpublished final : std::runtime_error {
    Unpublished() : std::runtime_error("checkpoint not published") {}
};

struct Unconfirmed final : std::runtime_error {
    Unconfirmed() : std::runtime_error("checkpoint publication unconfirmed") {}
};

template <class Sync> void stage(int directory, std::span<const unsigned char> bytes, Sync &sync) {
    // One private directory per cut, one writer at a time. Reap the old
    // writer before retrying. Never recover from unconfirmed staging bytes.
    constexpr auto pending = ".pilot.pending";
    if (unlinkat(directory, pending, 0) != 0 && errno != ENOENT)
        throw Unpublished{};
    const int file = openat(directory, pending, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
    if (file < 0)
        throw Unpublished{};
    const bool written =
        fchmod(file, 0600) == 0 &&
        write(file, bytes.data(), bytes.size()) == static_cast<ssize_t>(bytes.size()) &&
        sync(file) == 0;
    if (close(file) != 0 || !written ||
        renameat2(directory, pending, directory, "pilot", RENAME_NOREPLACE) != 0) {
        unlinkat(directory, pending, 0);
        throw Unpublished{};
    }
}

template <class Checkpoint, class Sync = decltype(&fsync)>
void save(int directory, const Checkpoint &bytes, Sync sync = fsync) {
    // A previous attempt may have renamed the synchronized file but failed
    // before the directory sync was acknowledged. Never replace a conflict.
    if (const auto prior = read_checkpoint<Checkpoint>(directory))
        check(*prior == bytes, "checkpoint conflict");
    else
        stage(directory, bytes, sync);
    if (sync(directory) != 0)
        throw Unconfirmed{};
}

struct Endpoint {
    int channel;
    std::uint16_t port;
};

// Test workspace only. Declare before the children so that a failed rehearsal
// reaps them before removing either of the two reserved names.
class CheckpointStore {
  public:
    CheckpointStore() {
        check(mkdtemp(path_) != nullptr, "private checkpoint directory failed");
        directory = open(path_, O_DIRECTORY | O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
        if (directory < 0) {
            rmdir(path_);
            throw std::runtime_error("checkpoint directory unavailable");
        }
    }
    CheckpointStore(const CheckpointStore &) = delete;
    CheckpointStore &operator=(const CheckpointStore &) = delete;
    ~CheckpointStore() {
        if (directory >= 0) {
            unlinkat(directory, ".pilot.pending", 0);
            unlinkat(directory, "pilot", 0);
            close(directory);
            rmdir(path_);
        }
    }
    void finish() {
        check(unlinkat(directory, "pilot", 0) == 0 && rmdir(path_) == 0 &&
                  close(std::exchange(directory, -1)) == 0,
              "checkpoint cleanup failed");
    }
    int directory{-1};

  private:
    char path_[sizeof("maintenance-XXXXXX")] = "maintenance-XXXXXX";
};

// Clients inherit no directory descriptor. This is not a same-UID sandbox.
// Reap the old server before provisioning its replacement.
template <class Host> void restart_servers(Endpoint endpoint, Host host) {
    CheckpointStore store;
    const int directory = store.directory;
    Child source([&](int) { host(directory, endpoint, false); });
    source.join(18s);
    check(send_value(endpoint.channel, 'x'), "could not report server exit");
    Child restarted([&](int) { host(directory, endpoint, true); });
    restarted.join(8s);
    store.finish();
}

// Optional external rehearsal, not part of the SDK protocol.
inline void barrier(const char *message, std::chrono::seconds timeout = 4s) {
    std::puts(message);
    std::fflush(stdout);
    pollfd ready{STDIN_FILENO, POLLIN, 0};
    std::array<char, 3> answer{};
    const auto limit = std::chrono::duration_cast<std::chrono::milliseconds>(timeout);
    check(poll(&ready, 1, static_cast<int>(limit.count())) == 1 &&
              read(STDIN_FILENO, answer.data(), answer.size()) == 3 &&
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
