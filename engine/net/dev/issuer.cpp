#include "net/dev/issuer.hpp"
#include "net/transport/native_identity.hpp"
#include <algorithm>
#include <ctime>
#include <limits>
#include <new>
#include <openssl/evp.h>
#include <utility>

namespace ngen::net::dev {
namespace {
using Key = std::unique_ptr<EVP_PKEY, decltype(&EVP_PKEY_free)>;
using Digest = std::unique_ptr<EVP_MD_CTX, decltype(&EVP_MD_CTX_free)>;
// Pinned GNS 1.6.1: CMsgSteamDatagramCertificateRequest around a certificate
// containing only key_type=ED25519 and a 32-byte key. Reject everything else
// rather than copying any endpoint-provided identity, key type or attributes.
constexpr std::array<unsigned char, 6> request_prefix{10, 36, 8, 1, 18, 32};
constexpr std::size_t public_key_size = 32;
constexpr std::size_t identity_text_size = 4 + 2 * detail::identity_size; // gen:<hex>

bool valid(Subject subject) {
    return subject.identity &&
           (subject.role == EndpointRole::server || subject.role == EndpointRole::client);
}

// Private encoder for the fixed fields from the pinned certs.proto. The leaf
// contains the 22-byte identity, 32-byte key, 64-byte signature and small headers.
class Writer {
  public:
    void number(std::uint64_t value) {
        while (value >= 128) {
            byte(static_cast<unsigned char>((value & 127U) | 128U));
            value >>= 7U;
        }
        byte(static_cast<unsigned char>(value));
    }
    template <unsigned char Tag> void number_field(std::uint64_t value) {
        byte(Tag);
        number(value);
    }
    template <unsigned char Tag, unsigned Width> void fixed(std::uint64_t value) {
        byte(Tag);
        for (unsigned i = 0; i < Width; ++i) {
            byte(static_cast<unsigned char>(value & 255U));
            value >>= 8U;
        }
    }
    template <unsigned char Tag> void field(std::span<const unsigned char> value) {
        number_field<Tag>(value.size());
        for (const auto item : value)
            byte(item);
    }
    [[nodiscard]] std::span<const unsigned char> view() const {
        return std::span{data_}.first(size_);
    }

  private:
    void byte(unsigned char value) { data_.at(size_++) = value; }
    std::array<unsigned char, Issuer::leaf_capacity> data_{};
    std::size_t size_{};
};

std::uint64_t root_id(std::span<const unsigned char> public_key) {
    std::array<unsigned char, 32> hash{};
    unsigned int size{};
    if (EVP_Digest(public_key.data(), public_key.size(), hash.data(), &size, EVP_sha256(),
                   nullptr) != 1 ||
        size != hash.size())
        return 0;
    std::uint64_t id{};
    for (std::size_t i = 0; i < sizeof(id); ++i)
        id |= static_cast<std::uint64_t>(hash[i]) << (i * 8U);
    return id;
}
} // namespace

struct Issuer::Impl {
    Key key{nullptr, EVP_PKEY_free};
    std::array<unsigned char, public_key_size> root{};
    std::array<Subject, maximum_subjects> approved{};
    std::size_t count{};
    std::uint64_t id{};
};

Issuer::Issuer(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}
Issuer::~Issuer() = default;

Result<std::unique_ptr<Issuer>> Issuer::create(std::span<const Subject> approved) try {
    if (approved.empty())
        return Error::invalid;
    if (approved.size() > maximum_subjects)
        return Error::capacity;
    auto impl = std::make_unique<Impl>();
    bool server{};
    std::size_t clients{};
    for (const auto subject : approved) {
        const auto prior = std::span{impl->approved}.first(impl->count);
        if (!valid(subject) || std::ranges::find(prior, subject) != prior.end())
            return Error::invalid;
        if (subject.role == EndpointRole::server) {
            if (std::exchange(server, true))
                return Error::invalid;
        } else if (++clients > connection_capacity) {
            return Error::capacity;
        }
        impl->approved[impl->count++] = subject;
    }
    impl->key.reset(EVP_PKEY_Q_keygen(nullptr, nullptr, "ED25519"));
    auto size = impl->root.size();
    if (!impl->key || EVP_PKEY_get_raw_public_key(impl->key.get(), impl->root.data(), &size) != 1 ||
        size != impl->root.size())
        return Error::closed;
    impl->id = root_id(impl->root);
    if (!impl->id)
        return Error::closed;
    return std::unique_ptr<Issuer>(new Issuer(std::move(impl)));
} catch (const std::bad_alloc &) {
    return Error::capacity;
}

std::array<unsigned char, 32> Issuer::root_public_key() const { return impl_->root; }

Result<std::size_t> Issuer::issue(Subject subject, std::span<const unsigned char> request,
                                  std::span<unsigned char> leaf,
                                  std::chrono::seconds lifetime) const {
    const auto approved = std::span{impl_->approved}.first(impl_->count);
    if (std::ranges::find(approved, subject) == approved.end() || lifetime.count() <= 0 ||
        lifetime > maximum_lifetime || request.size() != request_prefix.size() + public_key_size ||
        !std::ranges::equal(request.first(request_prefix.size()), request_prefix))
        return Error::invalid;
    const auto key = request.subspan(request_prefix.size());
    if (std::ranges::all_of(key, [](unsigned char byte) { return byte == 0; }))
        return Error::invalid;
    const auto now = std::time(nullptr);
    if (now <= 0 || !std::in_range<std::uint32_t>(now))
        return Error::closed;
    const auto created = static_cast<std::uint32_t>(now);
    const auto duration = static_cast<std::uint32_t>(lifetime.count());
    if (duration > std::numeric_limits<std::uint32_t>::max() - created)
        return Error::overflow;

    const auto native = detail::identity(subject.role, subject.identity);
    std::array<char, SteamNetworkingIdentity::k_cchMaxString> rendered{};
    native.ToString(rendered.data(), rendered.size());
    const auto end = std::ranges::find(rendered, '\0');
    if (!std::cmp_equal(end - rendered.begin(), identity_text_size))
        return Error::closed;
    const auto name =
        std::span<const unsigned char>(reinterpret_cast<const unsigned char *>(rendered.data()),
                                       static_cast<std::size_t>(end - rendered.begin()));

    Writer body;
    body.number_field<8>(1);               // key_type = ED25519
    body.field<18>(key);                   // key_data
    body.fixed<69, 4>(created);            // time_created
    body.fixed<77, 4>(created + duration); // time_expiry
    body.number_field<80>(application_id);
    body.field<98>(name); // identity_string

    const auto bytes = body.view();
    std::array<unsigned char, 64> signature{};
    auto size = signature.size();
    Digest signing(EVP_MD_CTX_new(), EVP_MD_CTX_free);
    if (!signing ||
        EVP_DigestSignInit(signing.get(), nullptr, nullptr, nullptr, impl_->key.get()) != 1 ||
        EVP_DigestSign(signing.get(), signature.data(), &size, bytes.data(), bytes.size()) != 1 ||
        size != signature.size())
        return Error::closed;
    Writer signed_leaf;
    signed_leaf.field<34>(bytes);        // cert
    signed_leaf.fixed<41, 8>(impl_->id); // ca_key_id
    signed_leaf.field<50>(signature);    // ca_signature
    const auto encoded = signed_leaf.view();
    if (encoded.size() > leaf.size())
        return Error::capacity;
    std::ranges::copy(encoded, leaf.begin());
    return encoded.size();
}
} // namespace ngen::net::dev
