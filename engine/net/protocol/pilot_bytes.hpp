#pragma once
#include <array>
#include <bit>
#include <cstdint>
#include <limits>
#include <span>
#include <type_traits>

// Private little-endian primitives for fixed-size flight records. Callers check
// the exact record size before reading; this is not a variable-length parser.
namespace ngen::net::pilot::detail {
static_assert(std::numeric_limits<float>::is_iec559 && sizeof(float) == 4);
static_assert(std::numeric_limits<double>::is_iec559 && sizeof(double) == 8);
template <class T>
using Bits = std::conditional_t<std::is_same_v<T, float>, std::uint32_t, std::uint64_t>;

class Writer {
  public:
    explicit Writer(std::span<unsigned char> bytes) : bytes_(bytes) {}
    void write(unsigned char value) { bytes_[offset_++] = value; }
    template <class U> void write(U value) {
        for (std::size_t i = 0; i < sizeof(U); ++i) {
            bytes_[offset_++] = static_cast<unsigned char>(value & 0xffU);
            value >>= 8U;
        }
    }
    template <class T, std::size_t N> void real(const std::array<T, N> &items) {
        for (const auto value : items)
            write(std::bit_cast<Bits<T>>(value));
    }

  private:
    std::span<unsigned char> bytes_;
    std::size_t offset_{};
};
class Reader {
  public:
    explicit Reader(std::span<const unsigned char> bytes) : bytes_(bytes) {}
    unsigned char byte() { return bytes_[offset_++]; }
    template <class U> U read() {
        U value{};
        for (std::size_t i = 0; i < sizeof(U); ++i)
            value |= static_cast<U>(bytes_[offset_++]) << (i * 8U);
        return value;
    }
    template <class T, std::size_t N> void real(std::array<T, N> &items) {
        for (auto &value : items)
            value = std::bit_cast<T>(read<Bits<T>>());
    }

  private:
    std::span<const unsigned char> bytes_;
    std::size_t offset_{};
};
} // namespace ngen::net::pilot::detail
