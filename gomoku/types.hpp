#ifndef GOMOKU_TYPES_HPP
#define GOMOKU_TYPES_HPP

#include <array>
#include <bit>
#include <cassert>
#include <cstddef>
#include <cstdint>

namespace gomoku
{
inline constexpr int N = 15;
inline constexpr int Cells = N * N;
inline constexpr int Center = Cells / 2;
inline constexpr int Empty = 0;
inline constexpr int Black = 1;
inline constexpr int White = 2;
struct Position
{
    int row;
    int col;
    constexpr Position(int row, int col) noexcept : row(row), col(col) {}
    constexpr explicit Position(int index) noexcept
        : row(index / N), col(index % N) {}
    constexpr int index() const noexcept
    {
        return row * N + col;
    }
    constexpr bool inside() const noexcept
    {
        return 0 <= row && row < N && 0 <= col && col < N;
    }
    constexpr Position &operator+=(Position other) noexcept
    {
        row += other.row;
        col += other.col;
        return *this;
    }
    friend constexpr Position operator+(Position lhs, Position rhs) noexcept
    {
        return lhs += rhs;
    }
    constexpr Position &operator-=(Position other) noexcept
    {
        row -= other.row;
        col -= other.col;
        return *this;
    }
    friend constexpr Position operator-(Position lhs, Position rhs) noexcept
    {
        return lhs -= rhs;
    }
    constexpr Position &operator*=(int multiplier) noexcept
    {
        row *= multiplier;
        col *= multiplier;
        return *this;
    }
    friend constexpr Position operator*(Position pos, int multiplier) noexcept
    {
        pos *= multiplier;
        return pos;
    }
    friend constexpr Position operator*(int multiplier, Position pos) noexcept
    {
        pos *= multiplier;
        return pos;
    }
    constexpr bool operator==(const Position &) const noexcept = default;
};
inline constexpr std::array Directions{Position{1, 0}, Position{0, 1}, Position{1, 1}, Position{1, -1}};
struct Grid : std::array<std::uint8_t, Cells>
{
    using array::operator[];
    std::uint8_t &operator[](const Position &pos)
    {
        return (*this)[pos.index()];
    }
    const std::uint8_t &operator[](const Position &pos) const
    {
        return (*this)[pos.index()];
    }
};
inline constexpr std::size_t Combinations = 715, Joint = 100, Extra = 6;
inline constexpr std::size_t InputSize = 2 * Combinations + Joint + Extra;  // 1536
inline constexpr int WindowCount = 2 * N * (N - 4) + 2 * (N - 4) * (N - 4); // 572
using Window = std::array<int, 5>;
struct WindowRef
{
    std::uint16_t window_id, bit_shift;
};
// 比特棋盘/比特遮罩，每个位置只有0/1两中状态，类似std::bitset
struct Bitboard
{
    std::array<std::uint64_t, 4> bits{};
    constexpr void set(int pos)
    {
        bits[pos / 64] |= 1ULL << (pos % 64);
    }
    constexpr void set(Position pos)
    {
        set(pos.index());
    }
    constexpr void set(int pos, bool value)
    {
        if (value)
            set(pos);
        else
            reset(pos);
    }
    constexpr void set(Position pos, bool value)
    {
        set(pos.index(), value);
    }
    constexpr void reset(int pos)
    {
        bits[pos / 64] &= ~(1ULL << (pos % 64));
    }
    constexpr void reset(Position pos)
    {
        reset(pos.index());
    }
    constexpr bool test(int pos) const
    {
        return bits[pos / 64] >> (pos % 64) & 1;
    }
    constexpr bool test(Position pos) const
    {
        return test(pos.index());
    }
    // 弹出最低位的1，并返回其位置；若不存在，返回-1
    constexpr int pop_first()
    {
        for (std::size_t i = 0; i < bits.size(); i++)
            if (std::uint64_t x = bits[i])
            {
                bits[i] = x & (x - 1);
                return i * 64 + std::countr_zero(x);
            }
        return -1;
    }
    constexpr int first() const
    {
        Bitboard v = *this;
        return v.pop_first();
    }
    constexpr int count() const
    {
        int count = 0;
        for (std::size_t i = 0; i < bits.size(); i++)
            count += std::popcount(bits[i]);
        return count;
    }
    constexpr void flip(int pos)
    {
        bits[pos / 64] ^= 1ULL << (pos % 64);
    }
    constexpr void flip(Position pos)
    {
        flip(pos.index());
    }
    constexpr Bitboard &operator^=(const Bitboard &other)
    {
        for (std::size_t i = 0; i < bits.size(); i++)
            bits[i] = bits[i] ^ other.bits[i];
        return *this;
    }
    friend constexpr Bitboard operator^(Bitboard lhs, const Bitboard &rhs)
    {
        lhs ^= rhs;
        return lhs;
    }
    constexpr Bitboard &operator&=(const Bitboard &other)
    {
        for (std::size_t i = 0; i < bits.size(); i++)
            bits[i] = bits[i] & other.bits[i];
        return *this;
    }
    friend constexpr Bitboard operator&(Bitboard lhs, const Bitboard &rhs)
    {
        lhs &= rhs;
        return lhs;
    }
    constexpr Bitboard &operator|=(const Bitboard &other)
    {
        for (std::size_t i = 0; i < bits.size(); i++)
            bits[i] = bits[i] | other.bits[i];
        return *this;
    }
    friend constexpr Bitboard operator|(Bitboard lhs, const Bitboard &rhs)
    {
        lhs |= rhs;
        return lhs;
    }
    // 对每个为1的位置，将其位置传入func
    template <typename Function>
    constexpr void for_each(Function &&func) const
    {
        for (std::size_t i = 0; i < bits.size(); i++)
            for (std::uint64_t x = bits[i]; x; x &= x - 1)
                func(64 * i + std::countr_zero(x));
    }
    constexpr bool operator==(const Bitboard &) const = default;
};
// 包含五个棋格的窗口的战术信息，只有当该窗口中的棋子全为一色且无墙壁时数据才有效，这时side为该色；否则数据无效，side为0
struct WindowInfo
{
    std::uint8_t side = 0;         // 当前窗口所属的一方
    std::uint8_t stone_count = 0;  // 窗口中棋子的数量
    std::uint8_t first_empty = 0;  // 第一个空格，供四子窗口和三子窗口使用
    std::uint8_t second_empty = 0; // 第二个空格，供三子窗口使用
    std::uint8_t heat = 0;         // 热度评分，从0到5分别为{0, 1, 8, 64, 0, 0}（因为四子或五子时直接胜利，热度无效，所以直接设置为0）
};
constexpr int opponent(int side) noexcept
{
    assert(side == Black || side == White);
    return 3 - side;
}
} // namespace gomoku

#endif // GOMOKU_TYPES_HPP