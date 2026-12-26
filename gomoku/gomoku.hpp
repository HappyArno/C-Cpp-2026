#ifndef GOMOKU_GOMOKU_HPP
#define GOMOKU_GOMOKU_HPP

#include "model.hpp"
#include <algorithm>
#include <array>
#include <bit>
#include <cassert>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <stdexcept>
#include <stop_token>
#include <utility>
#include <vector>

namespace gomoku
{
inline constexpr int Mate = 20000000, MateMin = Mate - Cells - 1;
inline constexpr int Inf = 30000000;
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
    Clock::time_point start;                                       // 搜索开始时间
    std::array<std::optional<Model::Accumulator>, 2> accumulators; // 两个行棋视角的累加器
    std::array<std::array<int, Cells>, 3> history{};               // 储存每一种颜色在每个位置落子时，历史上导致Beta剪枝的奖励分数，用于历史启发
    std::array<int, Cells + 1> killer;                             // 记录每个搜索层级ply最近一次导致非强制Beta剪枝的走法，用于杀手启发
    Result stats;                                                  // 搜索结果与统计信息
    int root_move = -1;
    Search(TranspositionTable &table, const Model *model, Options options, std::stop_token stop)
        : table(table), options(options), stop(std::move(stop)), start(Clock::now())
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
            (stats.nodes % 32 == 0 &&
             (stop.stop_requested() ||
              (options.timeout != options.timeout.zero() &&
               std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - start) >= options.timeout))))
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
    explicit Engine(const std::filesystem::path &model_path) : model(std::make_shared<const Model>(model_path)) {}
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
} // namespace gomoku

#endif // GOMOKU_GOMOKU_HPP