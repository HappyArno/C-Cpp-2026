#ifndef GOMOKU_BOARD_HPP
#define GOMOKU_BOARD_HPP

#include "types.hpp"
#include <algorithm>
#include <array>
#include <bit>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <stdexcept>
#include <vector>

namespace gomoku
{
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
} // namespace gomoku

#endif // GOMOKU_BOARD_HPP