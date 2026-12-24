#ifndef GOMOKU_HPP
#define GOMOKU_HPP

#include <algorithm>
#include <array>
#include <bit>
#include <cassert>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <limits>
#include <memory>
#include <optional>
#include <stdexcept>
#include <stop_token>
#include <string_view>
#include <utility>
#include <vector>
namespace fs = std::filesystem;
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
// alignas(64)要求整个Vec对象的起始地址必须是64字节的整数倍
template <std::size_t N, typename T = float, std::size_t Alignment = alignof(T)>
struct alignas(Alignment) Vec : std::array<T, N>
{
    // using array::array;
};
constexpr float relu(float value)
{
    if (value < 0)
        return 0;
    return value;
}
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
// 各种棋盘几何特征查找表
struct BoardGeometry
{
    std::array<Window, WindowCount> windows{};            // 所有长度为5的窗口
    std::array<std::vector<WindowRef>, Cells> windows_at; // 窗口的反向索引，指示一个棋格属于哪些窗口，以及它在窗口中的编码位置
    std::array<std::vector<Position>, Cells> neighbors;   // 每个棋格周围切比雪夫距离不超过2的棋格，用于指示哪些点值得考虑落子
    std::array<Bitboard, Cells> rays{};                   // 四条直线方向、两侧各延伸四格的点，用于指示哪些点的局部棋型可能发生变化
    constexpr BoardGeometry()
    {
        int id = 0;
        for (int p = 0; p < Cells; p++)
        {
            Position pos(p);
            // 构建neighbors
            for (int dr = -2; dr <= 2; dr++)
                for (int dc = -2; dc <= 2; dc++)
                {
                    Position current = pos + Position(dr, dc);
                    if (current != pos && current.inside())
                        neighbors[p].push_back(current);
                }
            for (Position direction : Directions)
            {
                // 构建rays
                for (int k : {-4, -3, -2, -1, 1, 2, 3, 4})
                {
                    Position current = pos + k * direction;
                    if (current.inside())
                        rays[p].set(current);
                }
                // 构建windows
                if ((pos + 4 * direction).inside()) // 窗口要完全在棋盘内
                {
                    for (int k = 0; k < 5; k++)
                    {
                        Position current = pos + k * direction;
                        windows[id][k] = current.index();
                        windows_at[current.index()].emplace_back(id, 2 * k); // 乘2是因为完整棋盘状态分割是2bit
                    }
                    id++;
                }
            }
        }
        assert(id == WindowCount);
    }
};
// 使用constexpr会报错，一是Constexpr evaluation hit maximum step limit；二是constexpr不允许含有动态分配的对象
inline const BoardGeometry geo{};
// Zobrist哈希
struct Zobrist
{
    // SplitMix64伪随机数生成
    static constexpr std::uint64_t ZobristSeed = 114514ULL;
    static constexpr auto generate_key = [](std::uint64_t index) {
        std::uint64_t z = ZobristSeed + (index + 1) * 0x9e3779b97f4a7c15ULL;
        z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ULL;
        z = (z ^ (z >> 27)) * 0x94d049bb133111ebULL;
        return z ^ (z >> 31);
    };
    // Zobrist随机数表
    static constexpr std::array<std::array<std::uint64_t, Cells>, 3> keys = [] {
        std::array<std::array<std::uint64_t, Cells>, 3> result{};
        for (int side = 0; side < result.size(); side++)
            for (int pos = 0; pos < Cells; pos++)
                result[side][pos] = generate_key(side * Cells + pos);
        return result;
    }();
    // Zobrist轮到谁下棋的随机数
    static constexpr std::uint64_t turn_key = generate_key(keys.size() * Cells);
    // Zobrist哈希值
    std::uint64_t key = 0;
    constexpr Zobrist() noexcept = default;
    constexpr explicit Zobrist(std::uint64_t key) : key(key) {}
    constexpr operator std::uint64_t() const noexcept
    {
        return key;
    }
    constexpr void toggle(int pos, int side) noexcept
    {
        key ^= keys[side][pos] ^ turn_key;
    }
};
// 窗口信息查找表
inline constexpr std::array<WindowInfo, 1024> window_info_table = [] {
    std::array<WindowInfo, 1024> result;
    for (int code = 0; code < result.size(); code++)
    {
        std::uint8_t empty[5]{}; // 记录空格在五格窗口中的位置
        std::uint8_t spaces = 0; // 空格数量
        std::uint8_t side = 0;   // 当前窗口所属的一方，未确定或无效时为0，以遇到的第一个棋子记
        for (int i = 0; i < 5; i++)
        {
            std::uint8_t stone = (code >> (2 * i)) & 3;
            if (stone == 0)
                empty[spaces++] = i;
            else if (stone == 3 || (side && side != stone))
            {
                side = 0;
                break;
            }
            else
                side = stone;
        }
        constexpr std::uint8_t heat_weight[] = {0, 1, 8, 64, 0, 0};
        if (side && spaces >= 1)
            result[code] = {
                .side = side,
                .stone_count = std::uint8_t(5 - spaces),
                .first_empty = empty[0],
                .second_empty = empty[1],
                .heat = heat_weight[5 - spaces],
            };
    }
    return result;
}();
// 记录其中一方的战术信息
struct Threats
{
    std::array<std::uint8_t, Cells> win_refs{};                     // win_refs[p]表示有多少个窗口将p作为唯一的成五点
    std::array<std::uint8_t, Cells> followup_counts{};              // followup_counts[p]：p能威胁多少个不同的成五点
    std::array<std::array<std::uint8_t, Cells>, Cells> edge_refs{}; // edge_refs[p][q]：有多少个三子窗口建立了从p到q的威胁关系
    Bitboard winning_moves;                                         // 成五点（落子即成五）
    Bitboard four_moves;                                            // 造四点（落子后产生至少一个成五点）
    Bitboard fork_moves;                                            // 双威胁点（落子后产生至少两个不同的成五点）
    // 更新直接获胜点
    void change_win(int pos, int delta)
    {
        std::uint8_t &refs = win_refs[pos];
        refs += delta;
        winning_moves.set(pos, refs > 0);
    }
    // 更新造四点和双威胁点
    void change_edge(int x, int y, int delta)
    {
        std::uint8_t &refs = edge_refs[x][y];
        bool before = refs > 0;
        refs += delta;
        bool after = refs > 0;
        if (before == after)
            return;
        std::uint8_t &count = followup_counts[x];
        count += after ? 1 : -1;
        four_moves.set(x, count >= 1);
        fork_moves.set(x, count >= 2);
    }
    // 根据窗口变化更新战术信息
    void apply_window(const Window &window, const WindowInfo &info, int delta)
    {
        if (info.stone_count == 4)
            change_win(window[info.first_empty], delta);
        if (info.stone_count == 3)
        {
            int x = window[info.first_empty];
            int y = window[info.second_empty];
            change_edge(x, y, delta);
            change_edge(y, x, delta);
        }
    }
    // 获取威胁计数
    std::array<int, 3> threat_counts() const
    {
        return {winning_moves.count(), four_moves.count(), fork_moves.count()};
    }
};
constexpr int grade(std::uint32_t key, int side)
{
    // 构造empty遮罩和blocked遮罩
    std::uint32_t empty_mask = 0, blocked_mask = 0;
    for (int i = 0; i < 8; i++)
    {
        int v = (key >> (2 * i)) & 3;
        if (v == 0)
            empty_mask |= 1u << i;
        else if (v != side)
            blocked_mask |= 1u << i;
    }
    // 提取信息
    std::uint32_t wins = 0, pairs[5]{}, triples[5]{}, pair_count = 0, triple_count = 0;
    for (int s = 0; s <= 4; s++)
    {
        // 遍历5格窗口
        std::uint32_t window = 15u << s;
        if (window & blocked_mask)
            continue;
        std::uint32_t mask = window & empty_mask;
        switch (std::popcount(mask))
        {
        case 0:
            return 9;
        case 1:
            wins |= mask;
            break;
        case 2:
            pairs[pair_count++] = mask;
            break;
        case 3:
            triples[triple_count++] = mask;
            break;
        }
    }
    if (wins)
        return std::popcount(wins) > 1 ? 8 : 7;
    else if (pair_count)
    {
        std::uint32_t forks = 0;
        for (std::uint32_t i = 0; i < pair_count; i++)
            for (std::uint32_t j = 0; j < i; j++)
                if (pairs[i] != pairs[j]) // 两个不同空位对{a,b}和{a,c}的交点a可以同时威胁b和c
                    forks |= pairs[i] & pairs[j];
        return 4 + std::min(2, std::popcount(forks));
    }
    else if (triple_count)
    {
        std::uint32_t improve = 0;
        for (std::uint32_t i = 0; i < triple_count; i++)
            for (std::uint32_t j = 0; j < i; j++)
            {
                std::uint32_t common = triples[i] & triples[j];
                if (std::popcount(common) == 2)
                    improve |= common;
            }
        return improve ? (std::popcount(improve) > 2 ? 3 : 2) : 1;
    }
    return 0;
}
// 各种特征查找表
struct FeatureTables
{
    // TODO: 黑白方视角的评级完全可以分开，而不是共用一个整数，但是后续就不能一起计算了，尚不清楚对性能的影响
    std::array<std::uint32_t, 65536> pattern_grades;     // 16bit局部棋型编码到棋型评级的映射，黑方视角的评级在低16位，白方视角的评级在高16位
    std::array<std::uint16_t, 10000> combination_ids;    // 四个方向的评级到715种组合编号的映射
    std::array<std::uint8_t, Combinations> max_grades{}; // 715种组合各自的最高方向评级
    FeatureTables()
    {
        init_grade();
        init_combinations();
    }
    void init_grade()
    {
        for (std::uint32_t key = 0; key < 65536; key++)
            pattern_grades[key] = grade(key, Black) + (grade(key, White) << 16);
    }
    void init_combinations()
    {
        int count = 0;
        for (int a = 0; a < 10; a++)
            for (int b = 0; b <= a; b++)
                for (int c = 0; c <= b; c++)
                    for (int d = 0; d <= c; d++)
                    {
                        max_grades[count] = std::uint8_t(a);
                        int permutation[4] = {d, c, b, a};
                        do
                        {
                            std::size_t index = permutation[0] + 10 * permutation[1] + 100 * permutation[2] + 1000 * permutation[3];
                            combination_ids[index] = std::uint16_t(count);
                        }
                        while (std::next_permutation(permutation, permutation + 4));
                        count++;
                    }
        assert(count == Combinations);
    }
};
inline const FeatureTables lut{};
// 双方四方向各715种状态组合
struct CombinationPair
{
    unsigned int us, them;
    unsigned int joint() const
    {
        return 10 * lut.max_grades[us] + lut.max_grades[them];
    }
};
// 以线的方式储存棋盘，每条线被编码为一个整数，包含所有横线、竖线、主对角线、副对角线
struct LineBoard
{
    // 棋格在四条完整直线中的编号及以该棋格为中心的9格窗口在其中的位移
    struct LineAddress
    {
        std::uint8_t line_ids[4], window_shifts[4];
    };
    static constexpr int LineCount = 6 * N - 2; // 88
    // 每个棋格在四条完整直线中的编号及以该棋格为中心的9格窗口在其中的位移
    static constexpr std::array<LineAddress, Cells> addresses = [] {
        std::array<LineAddress, Cells> result{};
        for (int p = 0; p < Cells; p++)
        {
            const Position pos(p);
            int line_ids[4] = {
                pos.row,
                N + pos.col,
                3 * N - 1 + pos.row - pos.col,
                4 * N - 1 + pos.row + pos.col,
            };
            for (int i = 0; i < 4; i++)
            {
                result[p].line_ids[i] = std::uint8_t(line_ids[i]);
                result[p].window_shifts[i] =
                    std::uint8_t(2 * (i == 0 ? pos.col : pos.row));
            }
        }
        return result;
    }();
    // 空棋盘的88条线的初始编码，包含边界
    static constexpr std::array<std::uint64_t, LineCount> empty_lines = [] {
        std::array<std::uint64_t, LineCount> result;
        result.fill(~std::uint64_t(0));
        for (const auto &address : addresses)
            for (int i = 0; i < 4; i++)
                result[address.line_ids[i]] &= ~(std::uint64_t(3) << (address.window_shifts[i] + 8));
        return result;
    }();
    std::array<std::uint64_t, LineCount> lines = empty_lines;
    void toggle(int pos, int side)
    {
        const LineAddress &address = addresses[pos];
        for (int i = 0; i < 4; i++)
            lines[address.line_ids[i]] ^= std::uint64_t(side) << (address.window_shifts[i] + 8);
    }
    CombinationPair get(int pos, int side) const
    {
        const LineAddress &address = addresses[pos];
        // 获取过该点的第i条线上的两边各延伸四格的窗口的评级
        auto get_grade = [&](int i) {
            std::uint32_t x = std::uint32_t(lines[address.line_ids[i]] >> address.window_shifts[i]);
            // 位0..7存左侧四格，位8..9为中心，位10..17存右侧四格
            // 跳过中心，把两侧拼成16位键，一次读出黑白双方的等级
            std::uint32_t pattern = (x & 0xff) | ((x >> 2) & 0xff00);
            return lut.pattern_grades[pattern];
        };
        // 低16位是黑棋，高16位是白棋；每组十进制编号至多为 9999，不会进位
        std::uint32_t packed_grade = get_grade(0) + 10 * get_grade(1) + 100 * get_grade(2) + 1000 * get_grade(3);
        const auto black = lut.combination_ids[packed_grade & 0xffff];
        const auto white = lut.combination_ids[packed_grade >> 16];
        return side == Black ? CombinationPair{black, white} : CombinationPair{white, black};
    }
};
// 手写棋型评分热度，用于决定优先搜索哪些走法
using HeatMap = std::array<std::array<int, Cells>, 3>;
// 增量维护双方战术信息
struct Tactics
{
    std::array<std::uint16_t, WindowCount> window_codes{}; // 每个窗口对应的16bit编码
    std::array<Threats, 2> threats{};                      // 黑白方的战术信息
    const Threats &operator[](int side) const
    {
        return threats[side - 1];
    }
    // 切换某棋格状态(走子或撤子)时更新双方战术信息，每次只访问包含p的窗口，最多20个（使用异或，所以走子和撤子操作相同）
    void toggle(int pos, int color, HeatMap *heat = nullptr)
    {
        // 更新每个包含该棋格的窗口的状态
        for (auto [window_id, bit_shift] : geo.windows_at[pos])
        {
            std::uint16_t &code = window_codes[window_id];
            const Window &window = geo.windows[window_id];
            const WindowInfo &before = window_info_table[code];
            code ^= std::uint16_t(color << bit_shift);
            const WindowInfo &after = window_info_table[code];
            // TODO: 感觉逻辑和Threats::apply_window与window_info_table分工不明确，逻辑杂糅（如WindowInfo::count）
            // 先移除旧贡献，再加入新贡献，相同成五点可能同时属于多个窗口
            if (before.stone_count >= 3)
                threats[before.side - 1].apply_window(window, before, -1);
            if (after.stone_count >= 3)
                threats[after.side - 1].apply_window(window, after, 1);
            if (heat && before.heat != after.heat)
            {
                // 一次只增减一颗棋子，若两个窗口都为单色，则颜色一定相同
                const int side = before.side ? before.side : after.side;
                const int delta = int(after.heat) - before.heat;
                for (int square : window)
                    (*heat)[side][square] += delta;
            }
        }
    }
};
// 使用RAII临时应用落子的战术影响，构造时更新Tactics状态，析构时撤销更新并恢复原状态
struct ScopedTacticalMove
{
    Tactics &state;
    int pos, side;
    ScopedTacticalMove(Tactics &tactics, int position, int color) : state(tactics), pos(position), side(color)
    {
        state.toggle(pos, side);
    }
    ~ScopedTacticalMove()
    {
        state.toggle(pos, side);
    }
    ScopedTacticalMove(const ScopedTacticalMove &) = delete;
    ScopedTacticalMove &operator=(const ScopedTacticalMove &) = delete;
};
constexpr int opponent(int side) noexcept
{
    assert(side == Black || side == White);
    return 3 - side;
}
struct Board
{
    Grid cells{};                     // 真正的棋盘
    Grid neighbor_counts{};           // 每个格子周围两格内的棋子数量
    LineBoard packed_lines;           // 88条完整直线的编码
    int side_to_move = Black;         // 当前行棋方
    int stone_count = 0;              // 棋子总数
    Zobrist zobrist_key;              // 当前局面的Zobrist哈希
    Bitboard candidates;              // 候选空格集合
    std::array<Bitboard, 2> occupied; // 黑白双方各自占据的位置集合
    Tactics tactics;                  // 窗口编码和双方威胁集合
    HeatMap heat{};                   // 各个格子的黑白棋型热度
    bool has_five(Position pos) const
    {
        std::uint8_t side = cells[pos];
        if (side == Empty)
            return false;
        for (Position direction : Directions)
        {
            int count = 1;
            for (int sign : {1, -1})
            {
                Position current = pos + sign * direction;
                while (current.inside() && cells[current] == side)
                {
                    count++;
                    current += sign * direction;
                }
            }
            if (count >= 5)
                return true;
        }
        return false;
    }
    void toggle(int pos, int color)
    {
        occupied[color - 1].flip(pos);
        packed_lines.toggle(pos, color);
        zobrist_key.toggle(pos, color);
        tactics.toggle(pos, color, &heat);
        side_to_move = opponent(side_to_move);
    }
    void play(int pos)
    {
        assert(pos >= 0 && pos < Cells && cells[pos] == Empty);
        for (Position neighbor : geo.neighbors[pos])
        {
            neighbor_counts[neighbor]++;
            if (neighbor_counts[neighbor] == 1 && cells[neighbor] == 0)
                candidates.set(neighbor);
        }
        cells[pos] = std::uint8_t(side_to_move);
        candidates.reset(pos);
        stone_count++;
        toggle(pos, side_to_move);
    }
    void undo(int pos)
    {
        assert(cells[pos] == opponent(side_to_move));
        cells[pos] = 0;
        if (neighbor_counts[pos])
            candidates.set(pos);
        for (Position neighbor : geo.neighbors[pos])
        {
            neighbor_counts[neighbor]--;
            if (neighbor_counts[neighbor] == 0)
                candidates.reset(neighbor);
        }
        stone_count--;
        toggle(pos, opponent(side_to_move));
    }
    void load(const Grid &grid)
    {
        if (stone_count)
            throw std::logic_error("load requires empty board");
        int black = std::count(grid.begin(), grid.end(), Black);
        int white = std::count(grid.begin(), grid.end(), White);
        if (black < white || black > white + 1 || *std::max_element(grid.begin(), grid.end()) > White)
            throw std::invalid_argument("invalid cell or stone counts");
        // 无禁手五子棋可交替取黑白子构造任意等价顺序，复用play建立全部增量状态
        int next[3]{}; // 当前已遍历到的黑白棋位置
        for (int i = 0; i < black + white; i++)
        {
            int pos = next[side_to_move];
            while (pos < Cells && grid[pos] != side_to_move)
                pos++;
            next[side_to_move] = pos + 1;
            play(pos);
            if (has_five(Position(pos)))
                throw std::invalid_argument("position already won");
        }
    }
};
/*
模型结构：
网络分支：1536棋盘特征 -> 16聚合特征 -> 12隐藏层输出 -> 1输出层输出
直连分支：1536棋盘特征 -> 1直连分支输出
最终输出：tanh(输出层输出 + 直连分支输出)
*/
struct Model
{
    static constexpr std::string_view Magic = "GLOCAL1";
    static constexpr std::size_t FeatureSize = 16;
    static constexpr std::size_t HiddenSize = 12;
    using FeatureRow = Vec<FeatureSize, float, /* Alignment = */ 64>;

    // 特征聚合 1536->16
    std::array<FeatureRow, InputSize> feature_weights{};
    FeatureRow feature_bias{};
    // 直连分支 1536->1
    Vec<InputSize> direct_weights{};
    float direct_bias{};
    // 隐藏层 16->12
    std::array<Vec<HiddenSize>, FeatureSize> hidden_weights{};
    Vec<HiddenSize> hidden_bias{};
    // 输出层 12->1
    Vec<HiddenSize> output_weights{};
    float output_bias{};

    template <typename T>
    static void read(std::ifstream &in, T &value)
    {
        in.read(reinterpret_cast<char *>(&value), sizeof(T));
    }
    template <typename T, std::size_t N>
    static void read(std::ifstream &in, std::array<T, N> &array)
    {
        in.read(reinterpret_cast<char *>(array.data()), sizeof(T) * array.size());
    }
    template <std::size_t N, typename T, std::size_t Alignment>
    static void read(std::ifstream &in, Vec<N, T, Alignment> &vec)
    {
        in.read(reinterpret_cast<char *>(vec.data()), sizeof(T) * N);
    }

    Model(const fs::path &model_path)
    {
        static_assert(sizeof(float) == 4 && std::numeric_limits<float>::is_iec559);
        static_assert(std::endian::native == std::endian::little);
        std::ifstream in(model_path, std::ios::binary);
        in.exceptions(std::ifstream::badbit | std::ifstream::failbit);
        char magic[Magic.size() + 1];
        in.read(magic, sizeof(magic));
        if (magic[Magic.size()] != '\0' || std::string_view(magic, Magic.size()) != Magic)
            throw std::runtime_error("Magic string doesn't match");
        std::uint32_t rows, cols;
        in.read(reinterpret_cast<char *>(&rows), sizeof(rows));
        in.read(reinterpret_cast<char *>(&cols), sizeof(cols));
        if (rows != InputSize || cols != FeatureSize + 1)
            throw std::runtime_error("Input or output don't match");
        // auto read_array = [&]<typename T>(T *data, std::size_t length = 1) {
        //     in.read(reinterpret_cast<char *>(data), sizeof(T) * length);
        // };
        // 特征聚合+直连分支
        for (std::size_t i = 0; i < InputSize; i++)
        {
            read(in, feature_weights[i]);
            read(in, direct_weights[i]);
        }
        read(in, feature_bias);
        read(in, direct_bias);
        // 隐藏层
        for (Vec<HiddenSize> &row : hidden_weights)
            read(in, row);
        read(in, hidden_bias);
        // 输出层
        read(in, output_weights);
        read(in, output_bias);
        if (in.peek() != std::char_traits<char>::eof())
            throw std::runtime_error("Unexpected extra model data");
    }
    // 第一层前16个特征
    using AccumulatedFeatures = Vec<FeatureSize, double, /* Alignment = */ 32>;
    // 传入只经过矩阵乘法没加过偏置的16+1特征进行模型运算
    float forward(const AccumulatedFeatures &feature_sum, double direct_sum) const
    {
        Vec<HiddenSize> hidden = hidden_bias; // 先加上偏置
        for (std::size_t i = 0; i < FeatureSize; i++)
        {
            const float feature = relu(feature_sum[i] + feature_bias[i]);
            for (std::size_t j = 0; j < HiddenSize; j++)
                hidden[j] += feature * hidden_weights[i][j];
        }
        float score = direct_sum + direct_bias + output_bias; // 先加上偏置
        for (int i = 0; i < HiddenSize; i++)
            score += output_weights[i] * relu(hidden[i]);
        return std::tanh(score);
    }
    // 使用空累加器从头评估完整局面
    float evaluate(const Board &board) const;

    // 每个候选点对应的16+1维加权贡献，包含own、opponent、joint
    struct PointContribution
    {
        Vec<FeatureSize> feature_values;
        float direct_value;
    };
    // 构造某一棋格处的PointContribution
    template <typename... Args>
    PointContribution contribution(const Args... indices) const
    {
        PointContribution result;
        result.direct_value = (... + direct_weights[indices]);
        for (int k = 0; k < FeatureSize; k++)
            result.feature_values[k] = (... + feature_weights[indices][k]);
        return result;
    }
    PointContribution contribution(CombinationPair pair) const
    {
        return contribution(
            pair.us,
            Combinations + pair.them,
            2 * Combinations + pair.joint()
        );
    }
    // NNUE增量评估累加器
    struct Accumulator;
};
// NNUE增量评估累加器
struct Model::Accumulator
{
    const Model &model;                            // 关联模型
    std::array<Bitboard, 2> occupied{};            // 上次更新时双方的棋子位置
    Bitboard candidates;                           // 上次更新时的候选点集合
    std::array<PointContribution, Cells> cached{}; // 上次评估时每个点对第一层的贡献
    std::array<int, Extra> threats{};              // 上次双方的全局战术特征计数
    AccumulatedFeatures feature_sum{};             // 所有贡献的16维累计结果
    double direct_sum = 0;                         // 所有直连贡献的累计结果
    explicit Accumulator(const Model &model) : model(model) {}
    // 替换某棋格的贡献
    void replace(int pos, const PointContribution &next)
    {
        PointContribution &old = cached[pos];
        direct_sum += double(next.direct_value) - old.direct_value;
        for (int k = 0; k < feature_sum.size(); k++)
            feature_sum[k] += double(next.feature_values[k]) - old.feature_values[k];
        old = next;
    }
    // 根据上一次评估的棋盘与当前棋盘的差异增量更新
    void update(const Board &board)
    {
        // 找出发生变化的棋子
        Bitboard changed = occupied[0] ^ board.occupied[0];
        changed |= occupied[1] ^ board.occupied[1];
        // 找出局部棋型受到影响的点
        Bitboard affected;
        for (int pos = changed.pop_first(); pos >= 0; pos = changed.pop_first())
            affected |= geo.rays[pos];
        // 找出候选点集合的变化
        const Bitboard changes = candidates ^ board.candidates;
        // 减掉移除的候选点的贡献
        const Bitboard removed = candidates & changes;
        removed.for_each([&](int p) {
            replace(p, {});
        });
        // 重新计算受影响的候选点，排除已经不是候选点的点
        affected |= changes;
        const Bitboard refresh = affected & board.candidates;
        refresh.for_each([&](int pos) {
            CombinationPair pair = board.packed_lines.get(pos, board.side_to_move);
            PointContribution next = model.contribution(pair);
            replace(pos, next);
        });
        // 更新6个全局战术特征，描述双方各自的成五点、造四点和双威胁点，只累加计数差
        int index = 0;
        for (int side : {board.side_to_move, opponent(board.side_to_move)})
            for (int count : board.tactics[side].threat_counts())
            {
                const int delta = count - threats[index];
                if (delta)
                {
                    const int row = InputSize - Extra + index;
                    direct_sum += double(delta) * model.direct_weights[row];
                    for (int k = 0; k < feature_sum.size(); k++)
                        feature_sum[k] += double(delta) * model.feature_weights[row][k];
                    threats[index] = count;
                }
                index++;
            }
        occupied = board.occupied;
        candidates = board.candidates;
    }
    // 完成神经网络前向计算
    float evaluate(const Board &board)
    {
        update(board);
        return model.forward(feature_sum, direct_sum);
    }
};
inline float Model::evaluate(const Board &board) const
{
    return Accumulator(*this).evaluate(board);
};
inline constexpr int Mate = 20000000, MateMin = Mate - Cells - 1;
static constexpr int Inf = 30000000;
// 置换表
struct TranspositionTable
{
    enum class Bound : std::uint8_t
    {
        Upper, // 真值 <= score
        Lower, // 真值 >= score
        Exact  // 在本次搜索所用的深度与候选范围内，真值 == score
    };
    // 置换表条目
    struct Entry
    {
        int score = 0;
        int move = -1;
        int depth = -1;
        int extra = -1;
        Bound bound = Bound::Exact;
    };
    struct Slot
    {
        std::uint64_t key = 0;
        std::uint32_t generation = 0;
        Entry entry{};
    };
    struct LeafSlot
    {
        std::uint64_t key = 0;
        int score = 0;
        std::uint32_t generation = 0;
    };
    static constexpr std::size_t HashBytes = 16 * 1024 * 1024;
    static constexpr std::size_t SlotCount = std::bit_floor(HashBytes / sizeof(Slot));
    static constexpr std::size_t LeafCount = 8192;
    static_assert(std::has_single_bit(SlotCount));
    static_assert(std::has_single_bit(LeafCount));
    // 使用std::vector而非std::array节省栈内存
    std::vector<Slot> slots;
    std::vector<LeafSlot> leaves;
    std::uint32_t generation = 1;
    TranspositionTable() : slots(SlotCount), leaves(LeafCount) {}
    std::size_t index(std::uint64_t key) const noexcept
    {
        return key & (SlotCount - 1);
    }
    std::size_t leaf_index(std::uint64_t key) const noexcept
    {
        return key & (LeafCount - 1);
    }
    // 将从根算起的杀棋距离换成从当前局面算起的距离，读表时再还原
    static int store_score(int score, int ply)
    {
        if (score >= MateMin)
            return score + ply;
        else if (score <= -MateMin)
            return score - ply;
        else
            return score;
    }
    static int load_score(int score, int ply)
    {
        if (score >= MateMin)
            return score - ply;
        else if (score <= -MateMin)
            return score + ply;
        else
            return score;
    }
    // 开始一次新的搜索
    void new_search()
    {
        generation++;
        if (generation == 0) // 当代数溢出到0的时候需要重置置换表，不然可能错乱
        {
            std::fill(slots.begin(), slots.end(), Slot{});
            std::fill(leaves.begin(), leaves.end(), LeafSlot{});
            generation = 1;
        }
    }
    std::optional<Entry> find(std::uint64_t key) const
    {
        const Slot &slot = slots[index(key)];
        if (slot.key != key || slot.generation != generation)
            return std::nullopt;
        return slot.entry;
    }
    // 保存搜索结果
    void store(std::uint64_t key, Entry entry)
    {
        slots[index(key)] = {
            key,
            generation,
            entry
        };
    }
    // 查询叶节点缓存
    std::optional<int> find_leaf(std::uint64_t key) const
    {
        const LeafSlot &slot = leaves[leaf_index(key)];
        if (slot.key != key ||
            slot.generation != generation)
            return std::nullopt;
        return slot.score;
    }
    // 保存叶节点结果
    void store_leaf(std::uint64_t key, int score)
    {
        leaves[leaf_index(key)] = {
            key,
            score,
            generation
        };
    }
};
struct Move
{
    int pos, rank;
};
struct MoveList
{
    // 递归中不用动态分配，只初始化实际写入的前count项
    std::array<Move, Cells> entries;
    int count = 0;
    void push(int pos, int rank)
    {
        assert(count < Cells);
        entries[count++] = {pos, rank};
    }
    void sort()
    {
        // 分数相等时按下标排序，使固定节点预算的实验可复现
        std::sort(entries.begin(), entries.begin() + count, [](Move a, Move b) {
            return a.rank != b.rank ? a.rank > b.rank : a.pos < b.pos;
        });
    }
};
struct ScopedMove
{
    Board &board;
    int pos;
    ScopedMove(Board &b, int p) : board(b), pos(p)
    {
        board.play(pos);
    }
    ~ScopedMove()
    {
        board.undo(pos);
    }
    ScopedMove(const ScopedMove &) = delete;
    ScopedMove &operator=(const ScopedMove &) = delete;
};
// 一次搜索
struct Search
{
    using Clock = std::chrono::steady_clock;
    struct Options
    {
        int depth = 16;                         // 普通搜索深度，单位为手
        std::chrono::milliseconds timeout{500}; // 软时限，0表示不限时
        std::uint64_t node_limit = 0;           // 节点预算，含连续冲四，0表示不限
    };
    struct Result
    {
        int move = -1;               // 行优先下标，满盘和棋为-1
        int score = 0;               // 根节点行棋方视角，depth为0时无有效分数
        int depth = 0;               // 最近一次完整搜索的深度
        std::uint64_t nodes = 0;     // 包含中断前已访问的节点
        std::uint64_t evals = 0;     // 实际静态评估次数
        std::uint64_t hits = 0;      // 置换表中深度和延伸预算均匹配的次数
        std::uint64_t leaf_hits = 0; // 叶节点缓存命中次数
        std::uint64_t proof = 0;     // 连续冲四访问的节点数，已计入nodes
        Clock::duration elapsed{0};  // 实际耗时
        bool interrupted = false;    // 是否被打断
    };
    static constexpr int Width = 16;     // 普通内部节点优先保留的走法数
    static constexpr int ExtraDepth = 8; // 每条路径可额外延伸的手数
    static constexpr int VcfDepth = 7;   // 连续冲四最多搜索的手数，含防守应手
    // 用于指示被打断的异常类
    struct Interrupted
    {
    };
    TranspositionTable &table;                                     // 置换表
    Options options;                                               // 搜索选项
    std::stop_token stop;                                          // 停止令牌，用于接收外部的搜索取消请求，中途停止搜索
    Clock::time_point start, deadline;                             // 搜索开始与截止时间
    std::array<std::optional<Model::Accumulator>, 2> accumulators; // 两个行棋视角的累加器
    std::array<std::array<int, Cells>, 3> history{};               // 储存每一种颜色在每个位置落子时，历史上导致Beta剪枝的奖励分数，用于历史启发
    std::array<int, Cells + 1> killer;                             // 记录每个搜索层级ply最近一次导致非强制Beta剪枝的走法，用于杀手启发
    Result stats;                                                  // 搜索结果与统计信息
    int root_move = -1;
    Search(TranspositionTable &table, const Model *model, Options options, std::stop_token stop)
        : table(table), options(options), stop(std::move(stop)), start(Clock::now()), deadline(start + options.timeout)
    {
        killer.fill(-1);
        if (model)
            for (auto &accumulator : accumulators)
                accumulator.emplace(*model);
    }
    void visit()
    {
        // 节点预算逐个检查，计时和取消每32个节点检查一次
        // 中断直接退出递归，避免把未完成分支误当成和棋写入置换表
        if ((options.node_limit && stats.nodes >= options.node_limit) ||
            (stats.nodes % 32 == 0 && (stop.stop_requested() || (options.timeout != options.timeout.zero() && Clock::now() >= deadline))))
            throw Interrupted();
        stats.nodes++;
    }
    // 手写的启发式评分，用于在模型不可用的时候使用
    static int evaluate_heuristic(const Board &board)
    {
        constexpr int weights[] = {0, 1, 12, 160, 3000, 0};
        int score = 0;
        for (auto code : board.tactics.window_codes)
        {
            const WindowInfo &info = window_info_table[code];
            if (info.side)
                score += info.side == board.side_to_move ? weights[info.stone_count] : -weights[info.stone_count];
        }
        return std::clamp(score, -1000000, 1000000);
    }
    // 评估棋局，使用NNUE模型或手写评分
    int evaluate(const Board &board)
    {
        stats.evals++;
        auto &accumulator = accumulators[board.side_to_move - 1];
        if (accumulator) // 加载了模型就使用模型
            return int(std::round(accumulator->evaluate(board) * 1000000));
        else // 否则使用启发式评分
            return evaluate_heuristic(board);
    }
    // 生成防御对方双威胁的候选点
    static Bitboard fork_defenses(const Board &board)
    {
        const Threats &them = board.tactics[opponent(board.side_to_move)];
        const int pos = them.fork_moves.first();
        assert(pos >= 0);
        // 包含自己的全部造四点，因为作为行棋方进攻更快对方必须防守
        Bitboard defenses = board.tactics[board.side_to_move].four_moves;
        // 包含对手的双威胁点pos
        defenses.set(pos);
        // 包含pos对应的两个后续成五点；如果大于二的话必须直接防御pos，否则必输，故不加入
        if (them.followup_counts[pos] == 2)
            for (int q = 0; q < Cells; q++)
                if (them.edge_refs[pos][q])
                    defenses.set(q);
        return defenses;
    }
    // 启发式计算候选走法的排序分数
    static int priority(const Board &board, int pos)
    {
        const int side = board.side_to_move, other = opponent(side);
        const Threats &us = board.tactics[side];
        const Threats &them = board.tactics[other];
        const int forks = 4000000 * us.fork_moves.test(pos) + 1600000 * them.fork_moves.test(pos); // 我方在该点形成双威胁 & 对方在该点形成双威胁
        const int fours = 700000 * us.four_moves.test(pos) + 120000 * them.four_moves.test(pos);   // 我方在该点造四 & 对方在该点造四
        const int heat = 80 * board.heat[side][pos] + 65 * board.heat[other][pos];                 // 我方棋型热度 & 对方棋型热度
        const Position offset = Position(pos) - Position(Center);
        const int center = N - 1 - std::abs(offset.row) - std::abs(offset.col); // 靠近棋盘中心
        return forks + fours + heat + 4 * board.neighbor_counts[pos] + center;  // 周围棋子数量
    }
    // 在搜索尚未完成时提供备用走法
    static int fallback(const Board &board)
    {
        const int side = board.side_to_move;
        // 成五点
        if (int win = board.tactics[side].winning_moves.first(); win >= 0)
            return win;
        // 防守点
        if (int block = board.tactics[opponent(side)].winning_moves.first(); block >= 0)
            return block;
        // 空棋盘直接下中间
        if (!board.stone_count)
            return Center;
        // 否则走priority()评分
        Move best{.pos = -1, .rank = -1};
        board.candidates.for_each([&](int pos) {
            const int rank = priority(board, pos);
            if (rank > best.rank)
                best = {pos, rank};
        });
        return best.pos;
    }
    // 生成、排序、筛选候选走法
    MoveList generate(const Board &board, int ply, int hash_move, int forced, bool fork) const
    {
        MoveList moves{};
        if (forced >= 0) // 对方有唯一成五点必须堵
        {
            moves.push(forced, 0);
            return moves;
        }
        else if (board.stone_count == 0) // 空棋盘直接下中间
        {
            moves.push(Center, 0);
            return moves;
        }
        // 候选点排序
        const int side = board.side_to_move;
        const Bitboard candidates = fork ? fork_defenses(board) : board.candidates;
        candidates.for_each([&](int pos) {
            // 历史分、同层的杀手着和上轮最佳着都参与排序
            int rank = priority(board, pos) + history[side][pos];
            if (killer[ply] == pos)
                rank += 6000;
            if (hash_move == pos)
                rank += 10000000;
            moves.push(pos, rank);
        });
        moves.sort();
        // 限制搜索宽度，根节点和防双威胁节点不截宽，普通内部节点额外保留双方全部造四点
        if (ply && !fork && moves.count > Width)
        {
            int n = Width;
            for (int i = Width; i < moves.count; i++)
            {
                const int pos = moves.entries[i].pos;
                if (board.tactics[side].four_moves.test(pos) || board.tactics[opponent(side)].four_moves.test(pos))
                    moves.entries[n++] = moves.entries[i];
            }
            moves.count = n;
        }
        return moves;
    }
    // 连续冲四搜索，返回找到的最短必胜路线的手数，如果在现有条件下没找到返回0
    int prove_four(Tactics &state, int attacker, int left)
    {
        if (left <= 0)
            return 0;
        visit();
        ++stats.proof;
        const auto &us = state[attacker];
        const auto &them = state[opponent(attacker)];
        // 判断能否直接获胜
        if (us.winning_moves.first() >= 0)
            return 1;
        if (left < 3 || them.winning_moves.count() > 1) // 这种情况下无法通过VCF取胜
            return 0;
        // 判断能否制造双威胁
        const int forced = them.winning_moves.first();
        const bool can_fork = forced >= 0 ? us.fork_moves.test(forced) : us.fork_moves.first() >= 0;
        if (can_fork)
            return 3; // 造出两个不同成五点，防一处，赢另一处
        if (left < 5)
            return 0;
        // 尝试所有普通冲四点
        Bitboard attacks = us.four_moves;
        if (forced >= 0)
            attacks &= them.winning_moves; // 如果对手已有成五点必须堵
        int best = 0;
        for (int p = attacks.pop_first(); p >= 0; p = attacks.pop_first())
        {
            ScopedTacticalMove attack(state, p, attacker);
            visit();
            ++stats.proof; // 强制应手也计入整次think的时间和节点预算
            const int block = us.winning_moves.first();
            assert(block >= 0 && us.winning_moves.count() == 1);
            ScopedTacticalMove defense(state, block, opponent(attacker));
            // 先减去刚才攻防的两手，如果已有结果再要求比best少一轮（2手）
            const int rest = best ? best - 4 : left - 2;
            const int distance = prove_four(state, attacker, rest);
            if (distance)
            {
                best = distance + 2;
                if (best <= 5)
                    return best; // 1、3手的可能性已在上面检查
            }
        }
        return best;
    }
    // 处理叶节点的战术证明与静态评估
    int leaf(Board &board, int ply)
    {
        if (auto cached = table.find_leaf(board.zobrist_key))
        {
            stats.leaf_hits++;
            return table.load_score(*cached, ply);
        }
        const int side = board.side_to_move;
        int distance = 0;
        if (board.tactics[side].four_moves.first() >= 0)
            distance = prove_four(board.tactics, side, VcfDepth);
        const int score = distance ? Mate - ply - distance : evaluate(board);
        table.store_leaf(board.zobrist_key, table.store_score(score, ply));
        return score;
    }
    // 实现核心博弈树搜索
    // depth：剩余普通搜索深度；extra：当前搜索路径剩余的额外延伸手数；ply：从根节点开始实际走过的手数
    int negamax(Board &board, int depth, int extra, int ply, int alpha, int beta)
    {
        visit();
        if (board.stone_count == Cells)
            return 0;
        const int side = board.side_to_move;
        const Threats &us = board.tactics[side];
        const Threats &them = board.tactics[opponent(side)];
        auto choose = [&](int move, int score) {
            // 根节点还要给调用方一个落点，内层只需把分数返回给父节点
            if (ply == 0)
                root_move = move;
            return score;
        };
        // 先判断确定性的战术结果，再考虑搜索深度
        if (int win = us.winning_moves.first(); win >= 0)
            return choose(win, Mate - ply - 1);
        const int count = them.winning_moves.count();
        if (count > 1) // 对手有两个不同的成五点，我们下一手至多封一个
            return choose(them.winning_moves.first(), -Mate + ply + 2);
        const int forced = count == 1 ? them.winning_moves.first() : -1;
        const int attack = forced >= 0 ? forced : us.fork_moves.first();
        if (attack >= 0 && us.fork_moves.test(attack)) // 被迫防守时，只有同一手能挡住对方且形成双威胁，才可直接报胜
            return choose(attack, Mate - ply - 3);
        // 搜索延伸，在危急情况继续搜索，若为唯一防点可以提前延伸，防双威胁只在碰到深度边界时延伸，两者共享上限
        const bool fork = forced < 0 && them.fork_moves.first() >= 0;
        const bool extend = extra > 0 && (forced >= 0 || (fork && depth <= 0));
        if (depth <= 0 && !extend)
            return leaf(board, ply);
        // 查询置换表
        const int original_alpha = alpha;
        int hash_move = -1;
        if (auto entry = table.find(board.zobrist_key))
        {
            hash_move = entry->move;
            if (ply > 0 && entry->depth == depth && entry->extra == extra)
            {
                stats.hits++;
                const int score = table.load_score(entry->score, ply);
                if (entry->bound == TranspositionTable::Bound::Exact ||
                    (entry->bound == TranspositionTable::Bound::Lower && score >= beta) ||
                    (entry->bound == TranspositionTable::Bound::Upper && score <= alpha))
                    return score;
            }
        }
        // 生成启发式排序后的走法
        MoveList moves = generate(board, ply, hash_move, forced, fork);
        if (moves.count == 0)
            return 0;
        // 搜索
        const int next_depth = extend ? depth : depth - 1;
        const int next_extra = extend ? extra - 1 : extra;
        int best = -Inf, best_move = -1;
        for (int i = 0; i < moves.count; i++)
        {
            const int pos = moves.entries[i].pos;
            ScopedMove child(board, pos);
            int value;
            if (i == 0)
            {
                // 换手意味着分数取负，大小顺序反转。父窗口 (a,b) 变为子窗口 (-b,-a)。
                value = -negamax(board, next_depth, next_extra, ply + 1, -beta, -alpha);
            }
            else
            {
                // 主要变例搜索(PVS)
                value = -negamax(board, next_depth, next_extra, ply + 1, -alpha - 1, -alpha); // 零窗口搜索
                if (value > alpha && value < beta)
                    value = -negamax(board, next_depth, next_extra, ply + 1, -beta, -alpha); // 没剪枝成功，需要完整搜索
            }
            if (value > best)
            {
                best = value;
                best_move = pos;
            }
            alpha = std::max(alpha, value);
            if (alpha >= beta) // Beta剪枝
            {
                if (forced < 0)
                {
                    killer[ply] = pos;
                    int &h = history[side][pos];
                    h = std::min(20'000, h + depth * depth);
                }
                break;
            }
        } // child离开作用域，棋盘和哈希都会还原
        // 将搜索结果写入置换表
        auto bound = TranspositionTable::Bound::Exact;
        if (best <= original_alpha)
            bound = TranspositionTable::Bound::Upper;
        else if (best >= beta)
            bound = TranspositionTable::Bound::Lower;
        table.store(board.zobrist_key, {table.store_score(best, ply), best_move, depth, extra, bound});
        return choose(best_move, best);
    }
    // 管理迭代加深及搜索中断
    Result iterative_deepening(Board &board)
    {
        stats.move = fallback(board);
        try
        {
            for (int depth = 1; stats.move >= 0 && depth <= options.depth; depth++)
            {
                root_move = -1;
                const int score = negamax(board, depth, ExtraDepth, 0, -Inf, Inf);
                // 若在negamax中途被打断，控制流直接进入catch，下面三项都不覆盖
                assert(root_move >= 0);
                stats.move = root_move;
                stats.score = score;
                stats.depth = depth;
                if (std::abs(score) >= MateMin || !board.stone_count) // 已找到杀棋分，或空盘约定只下天元
                    break;
            }
        }
        catch (const Interrupted &)
        {
            stats.interrupted = true;
        }
        stats.elapsed = Clock::now() - start;
        return stats;
    }
};
struct Engine
{
    std::shared_ptr<const Model> model;
    TranspositionTable table;
    Engine() = default;
    explicit Engine(std::shared_ptr<const Model> model) : model(std::move(model)) {}
    explicit Engine(const fs::path &model_path) : model(std::make_shared<const Model>(model_path)) {}
    Search::Result think(const Grid &grid, Search::Options options = {}, std::stop_token stop = {})
    {
        if (options.depth < 1 || options.depth > Cells || options.timeout < options.timeout.zero())
            throw std::invalid_argument("invalid search limits");
        Search search(table, model.get(), options, std::move(stop));
        std::unique_ptr board = std::make_unique<Board>(); // 战术表较大，放到堆上
        board->load(grid);
        table.new_search();
        return search.iterative_deepening(*board);
    }
};

#endif // GOMOKU_HPP