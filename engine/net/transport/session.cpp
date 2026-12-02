#include "net/transport/session.hpp"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstring>
#include <ctime>
#include <new>
#include <openssl/rand.h>
#include <steam/isteamnetworkingutils.h>
#include <steam/steamnetworkingsockets.h>
#include <utility>

namespace ngen::net {
namespace {
using Clock = std::chrono::steady_clock;
constexpr auto admission_timeout = std::chrono::seconds(2);
constexpr int close_reason = k_ESteamNetConnectionEnd_AppException_Min;
constexpr auto unauthenticated =
    static_cast<unsigned>(k_nSteamNetworkConnectionInfoFlags_Unauthenticated);
constexpr auto mode_flags =
    unauthenticated | static_cast<unsigned>(k_nSteamNetworkConnectionInfoFlags_Unencrypted);
enum class Role : unsigned char { server = 1, client = 2 };
constexpr unsigned char challenge_tag = 1;
constexpr unsigned char response_tag = 2;
constexpr unsigned char admitted_tag = 3;
using AdmissionFrame = std::array<unsigned char, 17>;
constexpr std::array<unsigned char, 1> admitted{admitted_tag};

SteamNetworkingIPAddr loopback(std::uint16_t port) {
    SteamNetworkingIPAddr endpoint{};
    endpoint.SetIPv4(0x7f000001, port);
    return endpoint;
}

SteamNetworkingIdentity identity(Role role, std::uint64_t id) {
    std::array<unsigned char, 9> binary{};
    binary[0] = static_cast<unsigned char>(role);
    for (std::size_t i = 0; i < 8; ++i)
        binary[i + 1] = static_cast<unsigned char>(id >> (8 * i));
    SteamNetworkingIdentity result{};
    result.SetGenericBytes(binary.data(), binary.size());
    return result;
}

std::uint64_t client_id(const SteamNetworkingIdentity &remote) {
    int size{};
    const auto *bytes = remote.GetGenericBytes(size);
    if (!bytes || size != 9 || bytes[0] != static_cast<unsigned char>(Role::client))
        return 0;
    std::uint64_t id{};
    for (std::size_t i = 0; i < 8; ++i)
        id |= static_cast<std::uint64_t>(bytes[i + 1]) << (8U * i);
    return id;
}

bool current(HSteamNetConnection connection) {
    const auto now = std::time(nullptr);
    const auto expiry = GameNetworkingSockets_NgenPeerExpiry(connection);
    return now >= 0 && expiry != 0 && std::cmp_less(now, expiry);
}

class Runtime {
  public:
    [[nodiscard]] Result<std::monostate> start(const Credentials &credentials, Role role) {
        if (!credentials.issue_leaf ||
            std::ranges::all_of(credentials.root_public_key, [](auto byte) { return byte == 0; }))
            return Error::invalid;
        if (owned_.test_and_set())
            return Error::busy;
        reserved_ = true;
        if (SteamNetworkingSockets())
            return Error::busy;
        SteamNetworkingErrMsg error{};
        if (!GameNetworkingSockets_Init(nullptr, error))
            return Error::closed;
        sockets_ = SteamNetworkingSockets();
        auto &utils = *SteamNetworkingUtils();
        // Standalone GNS permits anonymous and even plaintext development modes.
        // Set both IP auth knobs; localhost otherwise takes the more permissive one.
        if (!utils.SetGlobalConfigValueInt32(k_ESteamNetworkingConfig_IP_AllowWithoutAuth, 0) ||
            !utils.SetGlobalConfigValueInt32(k_ESteamNetworkingConfig_IPLocalHost_AllowWithoutAuth,
                                             0) ||
            !utils.SetGlobalConfigValueInt32(k_ESteamNetworkingConfig_Unencrypted, 0) ||
            !utils.SetGlobalConfigValueInt32(k_ESteamNetworkingConfig_SendBufferSize, 4096) ||
            !utils.SetGlobalConfigValueInt32(k_ESteamNetworkingConfig_RecvBufferSize, 4096) ||
            !utils.SetGlobalConfigValueInt32(k_ESteamNetworkingConfig_RecvBufferMessages, 8) ||
            !utils.SetGlobalConfigValueInt32(k_ESteamNetworkingConfig_RecvMaxMessageSize,
                                             static_cast<int>(payload_capacity)) ||
            !utils.SetGlobalConfigValueInt32(k_ESteamNetworkingConfig_TimeoutInitial, 2000))
            return Error::closed;
        int size = static_cast<int>(request_.size());
        if (!GameNetworkingSockets_NgenSetTrustRoot(credentials.root_public_key.data(),
                                                    application_id) ||
            !sockets_->GetCertificateRequest(&size, request_.data(), error) || size <= 0 ||
            std::cmp_greater(size, request_.size()))
            return Error::closed;
        request_size_ = static_cast<std::size_t>(size);
        const auto provisioned = install(credentials.issue_leaf);
        if (const auto *failure = std::get_if<Error>(&provisioned))
            return *failure;
        SteamNetworkingIdentity local{};
        if (!sockets_->GetIdentity(&local))
            return Error::invalid;
        int width{};
        const auto *id = local.GetGenericBytes(width);
        if (!id || width != 9 || id[0] != static_cast<unsigned char>(role) ||
            local == identity(role, 0))
            return Error::invalid;
        return std::monostate{};
    }

    [[nodiscard]] Result<std::monostate> install(const Credentials::IssueLeaf &issuer,
                                                 bool renewal = false) {
        if (!issuer)
            return Error::invalid;
        std::array<unsigned char, 4096> leaf{};
        std::size_t issued{};
        try {
            issued = issuer(std::span{request_}.first(request_size_), leaf);
        } catch (...) {
            return Error::closed;
        }
        // The caller may take long enough for the original leaf to expire.
        if (renewal && !GameNetworkingSockets_NgenLocalCertCurrent())
            return Error::closed;
        SteamNetworkingErrMsg error{};
        // The pinned verifier checks the original trust root and key, and
        // refuses a different identity after the initial leaf is installed.
        if (!issued || issued > leaf.size() ||
            !sockets_->SetCertificate(leaf.data(), static_cast<int>(issued), error) ||
            !GameNetworkingSockets_NgenLocalCertCurrent())
            return Error::invalid;
        return std::monostate{};
    }

    Runtime() = default;
    Runtime(const Runtime &) = delete;
    Runtime &operator=(const Runtime &) = delete;
    ~Runtime() {
        if (sockets_)
            GameNetworkingSockets_Kill();
        if (reserved_)
            owned_.clear();
    }
    [[nodiscard]] ISteamNetworkingSockets *sockets() const { return sockets_; }

  private:
    static inline std::atomic_flag owned_;
    ISteamNetworkingSockets *sockets_{};
    // Only the public request is retained; GNS owns the private key.
    std::array<unsigned char, 512> request_{};
    std::size_t request_size_{};
    bool reserved_{};
};

bool send_frame(ISteamNetworkingSockets &api, HSteamNetConnection connection,
                std::span<const unsigned char> message) {
    return api.SendMessageToConnection(
               connection, message.data(), static_cast<std::uint32_t>(message.size()),
               k_nSteamNetworkingSend_ReliableNoNagle, nullptr) == k_EResultOK;
}
Result<QueueSample> sample_queue(ISteamNetworkingSockets &api, HSteamNetConnection connection) {
    SteamNetConnectionRealTimeStatus_t native{};
    if (api.GetConnectionRealTimeStatus(connection, &native, 0, nullptr) != k_EResultOK ||
        native.m_eState != k_ESteamNetworkingConnectionState_Connected || native.m_nPing < 0)
        return Error::closed;
    return QueueSample{static_cast<std::size_t>(std::max(0, native.m_cbPendingReliable)) +
                           static_cast<std::size_t>(std::max(0, native.m_cbPendingUnreliable)),
                       static_cast<std::size_t>(std::max(0, native.m_cbSentUnackedReliable)),
                       static_cast<unsigned>(native.m_nPing)};
}
struct ReleaseMessage {
    void operator()(SteamNetworkingMessage_t *message) const { message->Release(); }
};
using Message = std::unique_ptr<SteamNetworkingMessage_t, ReleaseMessage>;
Result<Message> read_frame(ISteamNetworkingSockets &api, HSteamNetConnection connection) {
    SteamNetworkingMessage_t *message{};
    if (api.ReceiveMessagesOnConnection(connection, &message, 1) < 0)
        return Error::closed;
    return Message(message);
}
bool valid_payload(const SteamNetworkingMessage_t &message) {
    return message.m_cbSize > 0 && !std::cmp_greater(message.m_cbSize, payload_capacity);
}

bool equals(const SteamNetworkingMessage_t &message, std::span<const unsigned char> expected) {
    return std::cmp_equal(message.m_cbSize, expected.size()) &&
           std::memcmp(message.m_pData, expected.data(), expected.size()) == 0;
}
} // namespace

struct Listener::Impl {
    struct Slot {
        enum class Stage : std::uint8_t { connecting, challenge_sent, admitted };
        HSteamNetConnection connection{};
        SteamNetworkingIdentity identity{};
        Clock::time_point deadline;
        AdmissionFrame expected{};
        Stage stage{Stage::connecting};
        net::Peer peer{};
    };

    Runtime runtime;
    HSteamListenSocket listener{};
    std::array<Slot, connection_capacity> peers{};
    std::array<SteamNetworkingIdentity, connection_capacity> approved{};
    std::size_t approved_count{}, limit{};
    ListenerStatus status;
    ListenerEvents *events{};
    // GNS delivers status callbacks synchronously from the owner calling RunCallbacks.
    static inline Impl *owner{};

    ~Impl() {
        if (owner != this)
            return;
        owner = nullptr;
        events = nullptr;
        for (auto &peer : peers)
            close(peer);
        stop_listening();
    }

    [[nodiscard]] ISteamNetworkingSockets &api() { return *runtime.sockets(); }
    void stop_listening() {
        if (listener != k_HSteamListenSocket_Invalid)
            api().CloseListenSocket(std::exchange(listener, k_HSteamListenSocket_Invalid));
    }
    void close(Slot &slot) {
        if (slot.connection == k_HSteamNetConnection_Invalid)
            return;
        const auto peer = slot.peer;
        api().CloseConnection(slot.connection, close_reason, nullptr, false);
        slot = {};
        if (events && peer.admission)
            events->left(peer);
    }
    Slot *find(net::Peer peer) {
        if (!peer.admission)
            return nullptr;
        const auto live = std::span{peers}.first(limit);
        const auto slot = std::ranges::find(live, peer, &Slot::peer);
        return slot == live.end() ? nullptr : &*slot;
    }
    static void changed(SteamNetConnectionStatusChangedCallback_t *event) {
        if (owner && owner->listener != k_HSteamListenSocket_Invalid &&
            event->m_info.m_hListenSocket == owner->listener &&
            event->m_info.m_eState == k_ESteamNetworkingConnectionState_Connecting)
            owner->accept(event->m_hConn);
    }
    void accept(HSteamNetConnection connection) {
        SteamNetConnectionInfo_t info{};
        if (!api().GetConnectionInfo(connection, &info) ||
            info.m_eState != k_ESteamNetworkingConnectionState_Connecting)
            return;
        const auto incoming = info.m_identityRemote;
        const auto allowed = std::span{approved}.first(approved_count);
        const auto slots = std::span{peers}.first(limit);
        const auto unused =
            std::ranges::find(slots, k_HSteamNetConnection_Invalid, &Slot::connection);
        const bool eligible = !(static_cast<unsigned>(info.m_nFlags) & unauthenticated) &&
                              current(connection) &&
                              std::ranges::find(allowed, incoming) != allowed.end() &&
                              std::ranges::none_of(slots, [&](const Slot &peer) {
                                  return peer.connection != k_HSteamNetConnection_Invalid &&
                                         peer.identity == incoming;
                              });
        if (eligible && unused != slots.end() &&
            api().AcceptConnection(connection) == k_EResultOK) {
            *unused = {
                connection, incoming, Clock::now() + admission_timeout, {}, Slot::Stage::connecting,
                {}};
            return;
        }
        if (eligible && unused == slots.end())
            ++status.full;
        else
            ++status.refused;
        api().CloseConnection(connection, close_reason, nullptr, false);
    }

    void poll_peer(Slot &peer) {
        SteamNetConnectionInfo_t info{};
        if (!api().GetConnectionInfo(peer.connection, &info)) {
            close(peer);
            return;
        }
        const bool pending = peer.stage != Slot::Stage::admitted;
        if (!current(peer.connection)) {
            ++status.expired;
            close(peer);
            return;
        }
        if (pending && Clock::now() >= peer.deadline) {
            ++status.refused;
            close(peer);
            return;
        }
        if (info.m_eState == k_ESteamNetworkingConnectionState_Connecting)
            return;
        if (info.m_eState != k_ESteamNetworkingConnectionState_Connected ||
            (static_cast<unsigned>(info.m_nFlags) & mode_flags)) {
            close(peer);
            return;
        }
        if (peer.stage == Slot::Stage::connecting) {
            auto &challenge = peer.expected;
            challenge[0] = challenge_tag;
            if (RAND_bytes(challenge.data() + 1, static_cast<int>(challenge.size() - 1)) != 1 ||
                !send_frame(api(), peer.connection, challenge)) {
                ++status.refused;
                close(peer);
                return;
            }
            challenge[0] = response_tag;
            peer.stage = Slot::Stage::challenge_sent;
        }
        const auto packet = read_frame(api(), peer.connection);
        const auto *message = std::get_if<Message>(&packet);
        if (!message) {
            close(peer);
            return;
        }
        if (!*message)
            return;
        if (!pending) {
            if (events && valid_payload(**message)) {
                const auto *bytes = static_cast<const unsigned char *>((*message)->m_pData);
                events->received(peer.peer,
                                 {bytes, static_cast<std::size_t>((*message)->m_cbSize)});
            } else {
                ++status.refused;
                close(peer);
            }
            return;
        }
        if (!equals(**message, peer.expected) || status.admitted == UINT64_MAX ||
            !send_frame(api(), peer.connection, admitted)) {
            ++status.refused;
            close(peer);
            return;
        }
        peer.expected = {};
        peer.stage = Slot::Stage::admitted;
        peer.peer = {client_id(peer.identity), ++status.admitted};
        if (events)
            events->joined(peer.peer);
    }

    ListenerStatus poll() {
        if (!GameNetworkingSockets_NgenLocalCertCurrent()) {
            for (auto &peer : peers) {
                if (peer.connection != k_HSteamNetConnection_Invalid)
                    ++status.expired;
                close(peer);
            }
            stop_listening();
        }
        api().RunCallbacks();
        const auto slots = std::span{peers}.first(limit);
        for (auto &peer : slots) {
            if (peer.connection != k_HSteamNetConnection_Invalid)
                poll_peer(peer);
        }
        status.active = status.pending = 0;
        for (const auto &peer : slots) {
            if (peer.connection == k_HSteamNetConnection_Invalid)
                continue;
            if (peer.stage == Slot::Stage::admitted)
                ++status.active;
            else
                ++status.pending;
        }
        return status;
    }
};

Listener::Listener(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}
Listener::~Listener() = default;
Result<std::unique_ptr<Listener>> Listener::open(const Credentials &credentials, std::uint16_t port,
                                                 std::span<const std::uint64_t> approved_clients,
                                                 std::size_t capacity, ListenerEvents *events) try {
    if (!port || !capacity || capacity > connection_capacity || approved_clients.empty() ||
        approved_clients.size() > connection_capacity)
        return Error::invalid;
    auto impl = std::make_unique<Impl>();
    impl->limit = capacity;
    impl->events = events;
    for (const auto client : approved_clients) {
        const auto allowed = std::span{impl->approved}.first(impl->approved_count);
        const auto value = identity(Role::client, client);
        if (!client || std::ranges::find(allowed, value) != allowed.end())
            return Error::invalid;
        impl->approved[impl->approved_count++] = value;
    }
    const auto started = impl->runtime.start(credentials, Role::server);
    if (const auto *error = std::get_if<Error>(&started))
        return *error;
    SteamNetworkingConfigValue_t callback;
    callback.SetPtr(k_ESteamNetworkingConfig_Callback_ConnectionStatusChanged,
                    reinterpret_cast<void *>(&Impl::changed));
    impl->listener = impl->api().CreateListenSocketIP(loopback(port), 1, &callback);
    if (impl->listener == k_HSteamListenSocket_Invalid)
        return Error::closed;
    Impl::owner = impl.get();
    return std::unique_ptr<Listener>(new Listener(std::move(impl)));
} catch (const std::bad_alloc &) {
    return Error::capacity;
}
Result<std::monostate> Listener::renew(const Credentials::IssueLeaf &issuer) {
    if (impl_->listener == k_HSteamListenSocket_Invalid ||
        !GameNetworkingSockets_NgenLocalCertCurrent())
        return Error::closed;
    return impl_->runtime.install(issuer, true);
}
ListenerStatus Listener::poll() { return impl_->poll(); }
Result<std::monostate> Listener::send(Peer peer, std::span<const unsigned char> frame) {
    if (frame.empty() || frame.size() > payload_capacity)
        return Error::invalid;
    const auto *slot = impl_->find(peer);
    if (!slot || !GameNetworkingSockets_NgenLocalCertCurrent() || !current(slot->connection))
        return Error::closed;
    if (!send_frame(impl_->api(), slot->connection, frame))
        return Error::busy;
    return std::monostate{};
}
Result<QueueSample> Listener::sample(Peer peer) {
    const auto *slot = impl_->find(peer);
    if (!slot || !GameNetworkingSockets_NgenLocalCertCurrent() || !current(slot->connection))
        return Error::closed;
    return sample_queue(impl_->api(), slot->connection);
}
void Listener::disconnect(Peer peer) {
    if (auto *slot = impl_->find(peer))
        impl_->close(*slot);
}

struct Client::Impl {
    Runtime runtime;
    HSteamNetConnection connection{};
    SteamNetworkingIdentity expected{};
    const Clock::time_point deadline = Clock::now() + admission_timeout;
    ClientStatus state{ClientStatus::pending};
    bool responded{};

    ~Impl() { close(); }
    ClientStatus close() {
        if (connection != k_HSteamNetConnection_Invalid)
            runtime.sockets()->CloseConnection(
                std::exchange(connection, k_HSteamNetConnection_Invalid), close_reason, nullptr,
                false);
        return state = ClientStatus::closed;
    }
    ClientStatus poll() {
        if (state == ClientStatus::closed)
            return state;
        auto &api = *runtime.sockets();
        SteamNetConnectionInfo_t info{};
        if (!GameNetworkingSockets_NgenLocalCertCurrent() ||
            (state == ClientStatus::pending && Clock::now() >= deadline) ||
            !api.GetConnectionInfo(connection, &info))
            return close();
        if (info.m_eState == k_ESteamNetworkingConnectionState_Connecting)
            return state;
        if (info.m_eState != k_ESteamNetworkingConnectionState_Connected ||
            (static_cast<unsigned>(info.m_nFlags) & mode_flags) ||
            info.m_identityRemote != expected || !current(connection))
            return close();
        if (state == ClientStatus::admitted)
            return state;
        const auto packet = read_frame(api, connection);
        const auto *message = std::get_if<Message>(&packet);
        if (!message)
            return close();
        if (!*message)
            return state;
        if (responded) {
            if (state != ClientStatus::pending || !equals(**message, admitted))
                return close();
            return state = ClientStatus::admitted;
        }
        AdmissionFrame response{};
        if (!std::cmp_equal((*message)->m_cbSize, response.size()))
            return close();
        std::memcpy(response.data(), (*message)->m_pData, response.size());
        if (response[0] != challenge_tag)
            return close();
        response[0] = response_tag;
        if (!send_frame(api, connection, response))
            return close();
        responded = true;
        return state;
    }
};

Client::Client(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}
Client::~Client() = default;
Result<std::unique_ptr<Client>> Client::connect(const Credentials &credentials, std::uint16_t port,
                                                std::uint64_t expected_server) try {
    if (!port || !expected_server)
        return Error::invalid;
    auto impl = std::make_unique<Impl>();
    const auto started = impl->runtime.start(credentials, Role::client);
    if (const auto *error = std::get_if<Error>(&started))
        return *error;
    impl->expected = identity(Role::server, expected_server);
    impl->connection = impl->runtime.sockets()->ConnectByIPAddress(loopback(port), 0, nullptr);
    if (impl->connection == k_HSteamNetConnection_Invalid)
        return Error::closed;
    return std::unique_ptr<Client>(new Client(std::move(impl)));
} catch (const std::bad_alloc &) {
    return Error::capacity;
}
ClientStatus Client::poll() { return impl_->poll(); }
Result<std::monostate> Client::send(std::span<const unsigned char> frame) {
    if (frame.empty() || frame.size() > payload_capacity)
        return Error::invalid;
    if (poll() != ClientStatus::admitted)
        return Error::closed;
    if (!send_frame(*impl_->runtime.sockets(), impl_->connection, frame))
        return Error::busy;
    return std::monostate{};
}
Result<std::size_t> Client::receive(std::span<unsigned char> output) {
    if (output.size() < payload_capacity)
        return Error::capacity;
    if (poll() != ClientStatus::admitted)
        return Error::closed;
    const auto packet = read_frame(*impl_->runtime.sockets(), impl_->connection);
    const auto *message = std::get_if<Message>(&packet);
    if (!message || (*message && !valid_payload(**message))) {
        impl_->close();
        return Error::closed;
    }
    if (!*message)
        return std::size_t{};
    const auto count = static_cast<std::size_t>((*message)->m_cbSize);
    std::memcpy(output.data(), (*message)->m_pData, count);
    return count;
}
Result<QueueSample> Client::sample() {
    if (poll() != ClientStatus::admitted)
        return Error::closed;
    return sample_queue(*impl_->runtime.sockets(), impl_->connection);
}
} // namespace ngen::net
