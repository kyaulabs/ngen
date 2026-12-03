#pragma once
#include "core/values.hpp"
#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <span>

namespace ngen::net {

// A trusted launcher supplies the root and signs the endpoint's public GNS
// certificate request out of band. The callback runs at startup or explicit
// renewal; return the signed leaf size or zero on failure. The buffers are
// borrowed only during the call. GNS retains the endpoint's private key.
// The trusted launcher must authorize the identity it signs; requests only
// supply public key material. No account service is provided by this adapter.
struct Credentials {
    using IssueLeaf = std::function<std::size_t(std::span<const unsigned char> request,
                                                std::span<unsigned char> leaf)>;
    std::array<unsigned char, 32> root_public_key;
    IssueLeaf issue_leaf;
};
inline constexpr std::uint32_t application_id =
    0x4e47454e; // Private fixture scope, not a Steam AppID.
inline constexpr std::size_t connection_capacity = 32;
inline constexpr std::size_t payload_capacity = 128;
enum class EndpointRole : unsigned char { invalid, server, client };

// Server-side identity from the verified leaf and an admission serial scoped to
// one listener. A reconnect is not the previous connection.
struct Peer {
    std::uint64_t identity{}, admission{};
    auto operator<=>(const Peer &) const = default;
};

// Called on the listener's owner thread. A received span is borrowed only for
// the callback. Handlers may send or disconnect, but must not re-enter poll.
// Destruction closes the connections without calling the event sink.
class ListenerEvents {
  public:
    virtual ~ListenerEvents() = default;
    virtual void joined(Peer peer) noexcept = 0;
    virtual void left(Peer peer) noexcept = 0;
    virtual void received(Peer peer, std::span<const unsigned char> bytes) noexcept = 0;
};

struct ListenerStatus {
    std::size_t pending{}, active{};
    std::uint64_t admitted{}, refused{}, full{}, expired{};
};
enum class ClientStatus : std::uint8_t { pending, admitted, closed };
struct QueueSample {
    std::size_t pending_bytes{}, unacknowledged_bytes{};
    unsigned round_trip_ms{};
};

// Development transport: IPv4 loopback only, single owner thread and one
// endpoint per process. The optional events sink must outlive the listener.
// Poll drives admission, expiry and at most one frame per peer per call.
class Listener {
  public:
    [[nodiscard]] static Result<std::unique_ptr<Listener>>
    open(const Credentials &credentials, std::uint16_t port,
         std::span<const std::uint64_t> approved_clients, std::size_t capacity,
         ListenerEvents *events = nullptr);
    ~Listener();
    // Refresh a still-current listener using its original root, key and identity.
    // Existing peers keep their negotiated expiry; reconnect to use a new leaf.
    // The trusted callback runs synchronously and must not re-enter the endpoint.
    [[nodiscard]] Result<std::monostate> renew(const Credentials::IssueLeaf &issuer);
    [[nodiscard]] ListenerStatus poll();
    // Success queues one reliable ordered frame; it does not confirm delivery.
    [[nodiscard]] Result<std::monostate> send(Peer peer, std::span<const unsigned char> frame);
    [[nodiscard]] Result<QueueSample> sample(Peer peer);
    void disconnect(Peer peer);

  private:
    struct Impl;
    explicit Listener(std::unique_ptr<Impl> impl);
    std::unique_ptr<Impl> impl_;
};

class Client {
  public:
    [[nodiscard]] static Result<std::unique_ptr<Client>>
    connect(const Credentials &credentials, std::uint16_t port, std::uint64_t expected_server);
    ~Client();
    [[nodiscard]] ClientStatus poll();
    // Like Listener::send, this only queues a frame on an admitted connection.
    [[nodiscard]] Result<std::monostate> send(std::span<const unsigned char> frame);
    // Zero means no pending frame. Supply at least payload_capacity bytes.
    [[nodiscard]] Result<std::size_t> receive(std::span<unsigned char> output);
    [[nodiscard]] Result<QueueSample> sample();

  private:
    struct Impl;
    explicit Client(std::unique_ptr<Impl> impl);
    std::unique_ptr<Impl> impl_;
};
} // namespace ngen::net
