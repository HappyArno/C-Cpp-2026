#ifndef GOMOKU_MODEL_HPP
#define GOMOKU_MODEL_HPP

#include "board.hpp"
#include <array>
#include <bit>
#include <cassert>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <limits>
#include <stdexcept>
#include <string_view>

namespace gomoku
{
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

    Model(const std::filesystem::path &model_path)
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
} // namespace gomoku

#endif // GOMOKU_MODEL_HPP