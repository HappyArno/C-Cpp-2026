/*
无禁手五子棋
*/
#include <algorithm>
#include <array>
#include <cassert>
#include <cstdint>
#include <iomanip>
#include <iostream>
#include <optional>
#include <stdexcept>
#include <torch/csrc/inductor/aoti_package/model_package_loader.h>
#include <torch/torch.h>
#include <vector>
using namespace std;
constexpr size_t BOARD_SIZE = 15;
enum Side : int8_t
{
    black = 1,
    white = -1,
};
constexpr Side swap_side(Side side)
{
    // return static_cast<Side>(-static_cast<Side>(pieces)); // Rely underlying value
    return side == Side::black ? Side::white : Side::black;
}
struct Cell
{
    static constexpr int8_t EMPTY = 0;
    static constexpr int8_t BLACK = static_cast<int8_t>(Side::black);
    static constexpr int8_t WHITE = static_cast<int8_t>(Side::white);
    int8_t value = EMPTY;
    constexpr Cell() noexcept = default;
    constexpr Cell(Side side) noexcept : value(static_cast<int8_t>(side))
    {
        assert(side == Side::black || side == Side::white);
    }
    constexpr bool is_empty() const noexcept
    {
        return value == EMPTY;
    }
    constexpr explicit operator Side() const
    {
        if (is_empty())
            throw logic_error("Cell is empty");
        return static_cast<Side>(value);
    }
    constexpr Side side() const
    {
        return static_cast<Side>(*this);
    }
    constexpr bool operator==(Side side) const noexcept
    {
        return value == static_cast<int8_t>(side);
    }
    constexpr bool operator==(const Cell &) const noexcept = default; // Defaulted comparison operators are a C++20 feature
    // constexpr bool operator==(int8_t other) const noexcept
    // {
    //     return value == other;
    // }
    constexpr char to_char() const
    {
        switch (value)
        {
        case EMPTY:
            return '.';
        case BLACK:
            return 'X';
        case WHITE:
            return 'O';
        default:
            throw runtime_error("Unknown Cell state");
        }
    }
};
struct Position
{
    int x;
    int y;
    Position &operator+=(const Position &other)
    {
        x += other.x;
        y += other.y;
        return *this;
    }
    friend Position operator+(Position lhs, const Position &rhs)
    {
        lhs += rhs;
        return lhs;
    }
};
template <size_t board_size>
struct Board
{
    array<array<Cell, board_size>, board_size> board{}; // 值初始化&零初始化
    Cell &operator[](Position position)
    {
        return board[position.x][position.y];
    }
    Cell &at(size_t x, size_t y)
    {
        return board.at(x).at(y);
    }
    const Cell &at(size_t x, size_t y) const
    {
        return board.at(x).at(y);
    }
    Cell &at(Position position)
    {
        return board.at(position.x).at(position.y);
    }
    const Cell &at(Position position) const
    {
        return board.at(position.x).at(position.y);
    }
    static bool check_position(Position position)
    {
        return 0 <= position.x && position.x < board_size &&
               0 <= position.y && position.y < board_size;
    }
    bool check_win(Position position) const
    {
        if (!check_position(position))
            return false;
        Cell cell = at(position);
        if (cell.is_empty())
            return false;
        constexpr array<Position, 4> directions = {{
            {1, 0},  // 横向
            {0, 1},  // 纵向
            {1, 1},  // 主对角线
            {1, -1}, // 副对角线
        }};
        for (auto direction : directions)
        {
            size_t count = 1;
            for (int sign : {1, -1})
            {
                Position current{
                    position.x + sign * direction.x,
                    position.y + sign * direction.y
                };
                while (check_position(current) && at(current) == cell)
                {
                    count++;
                    if (count >= 5)
                        return true;
                    current.x += sign * direction.x;
                    current.y += sign * direction.y;
                }
            }
        }
        return false;
    }
    optional<Side> check_win() const
    {
        for (int i = 0; i < board_size; i++)
            for (int j = 0; j < board_size; j++)
            {
                Position position{i, j};
                if (check_win(position))
                    return at(position).side();
            }
        return nullopt;
    }
    bool check_win(Side side) const
    {
        return check_win() == side;
    }
    int evaluate(Side side) const
    {
        constexpr array<Position, 4> axes{{{1, 0}, {0, 1}, {1, 1}, {1, -1}}};
        constexpr array<int, 6> weight{0, 1, 8, 64, 512, 1048576};
        const Side opponent = swap_side(side);
        int total = 0;
        for (int i = 0; i < board_size; i++)
            for (int j = 0; j < board_size; j++)
                for (Position d : axes)
                {
                    Position end{i + 4 * d.x, j + 4 * d.y};
                    if (!check_position(end))
                        continue;
                    int mine = 0;
                    int theirs = 0;
                    Position position{i, j};
                    for (int k = 0; k < 5; k++)
                    {
                        const Cell &cell = at(position);
                        mine += (cell == side);
                        theirs += (cell == opponent);
                        position += d;
                    }
                    if (theirs == 0)
                        total += weight[mine];
                    if (mine == 0)
                        total -= weight[theirs];
                }
        return total;
    }
    // 启发式挑选要搜索的点
    vector<Position> generate_moves() const
    {
        bool has_stones = false;
        array<array<bool, board_size>, board_size> candidate{};
        for (int x = 0; x < board_size; x++)
            for (int y = 0; y < board_size; y++)
            {
                if (at(x, y).is_empty())
                    continue;
                has_stones = true;
                for (int dx = -2; dx <= 2; ++dx)
                    for (int dy = -2; dy <= 2; ++dy)
                    {
                        Position p{x + dx, y + dy};
                        if (check_position(p) && at(p).is_empty())
                            candidate[p.x][p.y] = true;
                    }
            }
        if (!has_stones)
            return {{static_cast<int>(board_size / 2), static_cast<int>(board_size / 2)}};
        vector<Position> moves;
        for (int x = 0; x < board_size; x++)
            for (int y = 0; y < board_size; y++)
                if (candidate[x][y])
                    moves.emplace_back(x, y);
        return moves;
    }
    using Score = float;
    static constexpr Score SCORE_INF = 2000.;
    static constexpr Score WIN_SCORE = 1000.;
    Score negamax(Side side, int depth, int ply, Score alpha, Score beta, auto &&evaluator, optional<Position> *best_move = nullptr)
    {
        // if (depth == 0)
        //     return evaluate(side);
        if (depth == 0)
            return evaluator(*this, side);
        Score best = -SCORE_INF;
        for (Position position : generate_moves())
        {
            Cell &cell = at(position);
            if (!cell.is_empty())
                continue;
            cell = side;
            Score score;
            if (check_win(position))
                score = WIN_SCORE - ply;
            else
                score = -negamax(swap_side(side), depth - 1, ply + 1, -beta, -alpha, evaluator);
            cell = Cell();
            if (score > best)
            {
                best = score;
                if (best_move)
                    *best_move = position;
            }
            alpha = max(alpha, best);
            if (alpha >= beta)
                return best;
        }
        return best == -SCORE_INF ? 0 : best;
    }
    Score negamax(Side side, int depth, auto &&evaluator, optional<Position> *best_move = nullptr)
    {
        return negamax(side, depth, 0, -SCORE_INF, SCORE_INF, evaluator, best_move);
    }
    void print() const
    {
        cout << "   ";
        for (size_t i = 1; i <= board_size; i++)
            cout << setw(2) << i;
        cout << "\n  ┌";
        for (size_t i = 0; i < 2 * board_size; i++)
            cout << "─";
        cout << "┐\n";
        for (size_t i = 0; i < board_size; i++)
        {
            cout << setw(2) << i + 1;
            cout << "│";
            for (const auto &cell : board[i])
                cout << " " << cell.to_char();
            cout << "│\n";
        }
        cout << "  └";
        for (size_t i = 0; i < 2 * board_size; i++)
            cout << "─";
        cout << "┘";
        cout << endl;
    }
};
struct NnueEvaluator
{
    static constexpr size_t INPUT_LENGTH = BOARD_SIZE * BOARD_SIZE * 2 + 2;
    torch::inductor::AOTIModelPackageLoader model;
    torch::Tensor input = torch::empty({1, INPUT_LENGTH}, torch::kFloat32);
    NnueEvaluator(const string &path) : model(path) {}
    float operator()(const Board<BOARD_SIZE> &board, Side side)
    {
        c10::InferenceMode guard;
        float *features = input.data_ptr<float>();
        for (size_t x = 0; x < BOARD_SIZE; x++)
            for (size_t y = 0; y < BOARD_SIZE; y++)
            {
                const Cell &cell = board.at(x, y);
                const size_t i = 2 * (x * BOARD_SIZE + y);
                features[i] = cell == Side::black;
                features[i + 1] = cell == Side::white;
            }
        features[INPUT_LENGTH - 2] = side == Side::black;
        features[INPUT_LENGTH - 1] = side == Side::white;
        return model.run({input}).front().item<float>();
    }
};
int main()
{
    NnueEvaluator evaluator("model2.pt2");
    Board<BOARD_SIZE> board;
    Side side = Side::black;
    for (;;)
    {
        board.print();
        Position position;
        if (side == Side::white)
        {
            optional<Position> move;
            float score = board.negamax(side, 4, evaluator, &move);
            if (!move)
            {
                cout << "Draw!" << endl;
                break;
            }
            position = *move;
            cout << "AI: " << position.x + 1 << ' ' << position.y + 1 << endl;
            cout << "Score: " << score << endl;
        }
        else
        {
            int x, y;
            if (!(cin >> x >> y))
                break;
            position = {x - 1, y - 1};
        }
        if (!board.check_position(position))
        {
            cerr << "Coordinates out of range!" << endl;
            continue;
        }
        Cell &cell = board.at(position);
        if (!cell.is_empty())
        {
            cerr << "This cell isn't empty!" << endl;
            continue;
        }
        cell = side;
        if (board.check_win(position))
        {
            board.print();
            cout << cell.to_char() << " win!" << endl;
            break;
        }
        side = swap_side(side);
    }
    return 0;
}

// https://docs.pytorch.org/cppdocs/
// https://docs.pytorch.org/cppdocs/installing.html
// https://docs.pytorch.org/docs/2.15/user_guide/torch_compiler/torch.compiler_aot_inductor.html
// cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
// cmake --build build
// GLOG_minloglevel=1 ./gomoku