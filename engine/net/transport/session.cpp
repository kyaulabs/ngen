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
            !utils.SetGlobalConfigValueInt32(k_ESteamNetworkingConfig_RecvMaxMessageSize, 64) ||
            !utils.SetGlobalConfigValueInt32(k_ESteamNetworkingConfig_TimeoutInitial, 2000))
            return Error::closed;
        std::array<unsigned char, 512> request{};
        int size = static_cast<int>(request.size());
        if (!GameNetworkingSockets_NgenSetTrustRoot(credentials.root_public_key.data(),
                                                    application_id) ||
            !sockets_->GetCertificateRequest(&size, request.data(), error) || size <= 0 ||
            std::cmp_greater(size, request.size()))
            return Error::closed;
        std::array<unsigned char, 4096> leaf{};
        std::size_t issued{};
        try {
            issued = credentials.issue_leaf(
                std::span{request}.first(static_cast<std::size_t>(size)), leaf);
        } catch (...) {
            return Error::closed;
        }
        SteamNetworkingIdentity local{};
        if (issued == 0 || issued > leaf.size() ||
            !sockets_->SetCertificate(leaf.data(), static_cast<int>(issued), error) ||
            !GameNetworkingSockets_NgenLocalCertCurrent() || !sockets_->GetIdentity(&local))
            return Error::invalid;
        int width{};
        const auto *id = local.GetGenericBytes(width);
        if (!id || width != 9 || id[0] != static_cast<unsigned char>(role) ||
            local == identity(role, 0))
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
    bool reserved_{};
};

bool send(ISteamNetworkingSockets &api, HSteamNetConnection connection,
          std::span<const unsigned char> message) {
    return api.SendMessageToConnection(
               connection, message.data(), static_cast<std::uint32_t>(message.size()),
               k_nSteamNetworkingSend_ReliableNoNagle, nullptr) == k_EResultOK;
}
struct ReleaseMessage {
    void operator()(SteamNetworkingMessage_t *message) const { message->Release(); }
};
using Message = std::unique_ptr<SteamNetworkingMessage_t, ReleaseMessage>;
Result<Message> receive(ISteamNetworkingSockets &api, HSteamNetConnection connection) {
    SteamNetworkingMessage_t *message{};
    if (api.ReceiveMessagesOnConnection(connection, &message, 1) < 0)
        return Error::closed;
    return Message(message);
}
bool equals(const SteamNetworkingMessage_t &message, std::span<const unsigned char> expected) {
    return std::cmp_equal(message.m_cbSize, expected.size()) &&
           std::memcmp(message.m_pData, expected.data(), expected.size()) == 0;
}
} // namespace

struct Listener::Impl {
    struct Peer {
        enum class Stage : std::uint8_t { connecting, challenge_sent, admitted };
        HSteamNetConnection connection{};
        SteamNetworkingIdentity identity{};
        Clock::time_point deadline;
        AdmissionFrame expected{};
        Stage stage{Stage::connecting};
    };

    Runtime runtime;
    HSteamListenSocket listener{};
    std::array<Peer, connection_capacity> peers{};
    std::array<SteamNetworkingIdentity, connection_capacity> approved{};
    std::size_t approved_count{}, limit{};
    ListenerStatus status;
    // GNS delivers status callbacks synchronously from the owner calling RunCallbacks.
    static inline Impl *owner{};

    ~Impl() {
        if (owner != this)
            return;
        owner = nullptr;
        for (auto &peer : peers)
            close(peer);
        stop_listening();
    }

    [[nodiscard]] ISteamNetworkingSockets &api() { return *runtime.sockets(); }
    void stop_listening() {
        if (listener != k_HSteamListenSocket_Invalid)
            api().CloseListenSocket(std::exchange(listener, k_HSteamListenSocket_Invalid));
    }
    void close(Peer &peer) {
        if (peer.connection != k_HSteamNetConnection_Invalid) {
            api().CloseConnection(peer.connection, close_reason, nullptr, false);
            peer = {};
        }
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
            std::ranges::find(slots, k_HSteamNetConnection_Invalid, &Peer::connection);
        const bool eligible = !(static_cast<unsigned>(info.m_nFlags) & unauthenticated) &&
                              current(connection) &&
                              std::ranges::find(allowed, incoming) != allowed.end() &&
                              std::ranges::none_of(slots, [&](const Peer &peer) {
                                  return peer.connection != k_HSteamNetConnection_Invalid &&
                                         peer.identity == incoming;
                              });
        if (eligible && unused != slots.end() &&
            api().AcceptConnection(connection) == k_EResultOK) {
            *unused = {connection,
                       incoming,
                       Clock::now() + admission_timeout,
                       {},
                       Peer::Stage::connecting};
            return;
        }
        if (eligible && unused == slots.end())
            ++status.full;
        else
            ++status.refused;
        api().CloseConnection(connection, close_reason, nullptr, false);
    }

    void poll_peer(Peer &peer) {
        SteamNetConnectionInfo_t info{};
        if (!api().GetConnectionInfo(peer.connection, &info)) {
            close(peer);
            return;
        }
        const bool pending = peer.stage != Peer::Stage::admitted;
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
        if (peer.stage == Peer::Stage::connecting) {
            auto &challenge = peer.expected;
            challenge[0] = challenge_tag;
            if (RAND_bytes(challenge.data() + 1, static_cast<int>(challenge.size() - 1)) != 1 ||
                !send(api(), peer.connection, challenge)) {
                ++status.refused;
                close(peer);
                return;
            }
            challenge[0] = response_tag;
            peer.stage = Peer::Stage::challenge_sent;
        }
        const auto packet = receive(api(), peer.connection);
        const auto *message = std::get_if<Message>(&packet);
        if (!message) {
            close(peer);
            return;
        }
        if (!*message)
            return;
        if (peer.stage != Peer::Stage::challenge_sent || !equals(**message, peer.expected) ||
            !send(api(), peer.connection, admitted)) {
            ++status.refused;
            close(peer);
            return;
        }
        peer.expected = {};
        peer.stage = Peer::Stage::admitted;
        ++status.admitted;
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
        status.active = status.pending = 0;
        for (auto &peer : std::span{peers}.first(limit)) {
            if (peer.connection != k_HSteamNetConnection_Invalid)
                poll_peer(peer);
            if (peer.connection == k_HSteamNetConnection_Invalid)
                continue;
            if (peer.stage == Peer::Stage::admitted)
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
                                                 std::size_t capacity) try {
    if (!port || !capacity || capacity > connection_capacity || approved_clients.empty() ||
        approved_clients.size() > connection_capacity)
        return Error::invalid;
    auto impl = std::make_unique<Impl>();
    impl->limit = capacity;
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
ListenerStatus Listener::poll() { return impl_->poll(); }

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
        const auto packet = receive(api, connection);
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
        if (!send(api, connection, response))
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
} // namespace ngen::net
