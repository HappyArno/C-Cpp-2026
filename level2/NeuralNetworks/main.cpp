/*
数据集：[UCI Optdigits](https://archive.ics.uci.edu/dataset/80/optical+recognition+of+handwritten+digits)
Documentation: optdigits.names
Training: optdigits.tra
Testing: optdigits.tes

由于我之前的项目cppnn-demo基于C++23，所以需要使用C++23编译：`g++ main.cpp -o main -O2 --std=c++23`
或者使用cmake编译：
```bash
cmake -B build
cmake --build build
```

使用`./main train`训练模型，保存至`model.bin`
使用`./main test`测试`model.bin`中的模型
使用`./main predict`通过`model.bin`中的模型预测`digit.txt`中的数字
*/
#include "cppnn-demo/data_structure.hpp"
#include "cppnn-demo/layer.hpp"
#include "cppnn-demo/loss.hpp"
#include "cppnn-demo/model.hpp"
#include <cassert>
#include <fstream>
#include <sstream>
using namespace std;
using namespace cppnn;
struct Sample
{
    Image<8, 8> image;
    uint8_t label;
    Sample(const string &line)
    {
        istringstream ss(line);
        ss.exceptions(istream::failbit | istream::badbit);
        string field;
        for (auto &row : image)
            for (auto &pixel : row)
            {
                getline(ss, field, ',');
                int int_pixel = stoi(field);
                // Optdigits的数据范围是[0, 16]
                if (!(0 <= int_pixel && int_pixel <= 16))
                    throw out_of_range("Optdigits pixel must be in [0, 16]");
                pixel = int_pixel / 16.;
            }
        getline(ss, field);
        int int_label = stoi(field);
        if (!(0 <= int_label && int_label <= 9))
            throw out_of_range("Optdigits label must be in [0, 9]");
        label = int_label;
    }
};
using Dataset = vector<Sample>;
Dataset load_optdigits(ifstream &file)
{
    Dataset dataset;
    string line;
    while (getline(file, line))
    {
        if (line.empty())
            continue;
        dataset.emplace_back(line);
    }
    return dataset;
}
Dataset load_optdigits(ifstream &&file)
{
    return load_optdigits(file);
}
// Multilayer perceptron
struct MLP
{
    using Dataset = ::Dataset;
    static constexpr size_t layer1_size = 16;
    static constexpr size_t layer2_size = 16;
    Linear<64, layer1_size> fc1;
    Linear<layer1_size, layer2_size> fc2;
    Linear<layer2_size, 10> fc3;
    template <typename Func>
    void for_each(Func &&f)
    {
        fc1.for_each(f);
        fc2.for_each(f);
        fc3.for_each(f);
    }
    void init()
    {
        fc1.init(he_init);
        fc2.init(he_init);
        fc3.init(xavier_init);
    }
    MLP &operator+=(const MLP &rhs)
    {
        fc1 += rhs.fc1;
        fc2 += rhs.fc2;
        fc3 += rhs.fc3;
        return *this;
    }
    MLP &operator*=(const double rhs)
    {
        for_each([rhs](double &a) { a *= rhs; });
        return *this;
    }
    Vec<10> forward(const Image<8, 8> &img) const
    {
        return img.flatten().apply(fc1).apply<ReLU>().apply(fc2).apply<ReLU>().apply(fc3).apply<softmax>();
    }
    bool test_sample(const Sample &sample) const
    {
        auto output = sample.image.apply(*this);
        return output.max() == sample.label;
    }
    double bp(const Sample &sample, MLP &gradient) const
    {
        auto layer1_l = sample.image.flatten().apply(fc1);
        auto layer1 = layer1_l.apply<ReLU>();
        auto layer2_l = layer1.apply(fc2);
        auto layer2 = layer2_l.apply<ReLU>();
        auto layer3_l = layer2.apply(fc3);
        Vec<10> target;
        target.fill(0);
        target[sample.label] = 1;
        auto layer3_linear_gradient = SoftmaxCategoricalCrossEntropyLoss::gradient(layer3_l, target);
        gradient.fc3 += fc3.gradient(layer2, layer3_linear_gradient);
        auto layer2_gradient = fc3.bp(layer3_linear_gradient);
        auto layer2_linear_gradient = ReLU::bp(layer2_l, layer2_gradient);
        gradient.fc2 += fc2.gradient(layer1, layer2_linear_gradient);
        auto layer1_gradient = fc2.bp(layer2_linear_gradient);
        auto layer1_linear_gradient = ReLU::bp(layer1_l, layer1_gradient);
        gradient.fc1 += fc1.gradient(sample.image.flatten(), layer1_linear_gradient);
        return SoftmaxCategoricalCrossEntropyLoss::execute(layer3_l, target);
    }
};
template <typename Network>
void train()
{
    Model<Network> model;
    model.init();
    Dataset train_dataset = load_optdigits(ifstream("optdigits.tra"));
    model.train(train_dataset, 20, 100, 0.5, 0.001);
    model.save("model.bin");
}
template <typename Network>
void test()
{
    Model<Network> model;
    model.load("model.bin");
    Dataset test_dataset = load_optdigits(ifstream("optdigits.tes"));
    model.test(test_dataset);
}
template <typename Network>
void predict()
{
    Model<Network> model;
    model.load("model.bin");
    Image<8, 8> image;
    ifstream file("digit.txt");
    file.exceptions(istream::failbit | istream::badbit);
    string field;
    for (auto &row : image)
        for (auto &pixel : row)
        {
            getline(file, field, ',');
            int int_pixel = stoi(field);
            // Optdigits的数据范围是[0, 16]
            if (!(0 <= int_pixel && int_pixel <= 16))
                throw out_of_range("Optdigits pixel must be in [0, 16]");
            pixel = int_pixel / 16.;
        }
    Vec<10> output = image.apply(model);
    cout << "Prediction: " << output.max() << endl;
}
int main(int argc, char *argv[])
{
    if (argc <= 1)
    {
        cerr << "Please input command" << endl;
        return 1;
    }
    cout << fixed << setprecision(3);
    string_view command = argv[1];
    if (command == "train")
        train<MLP>();
    else if (command == "test")
        test<MLP>();
    else if (command == "predict")
        predict<MLP>();
    else
    {
        cerr << "Unknown command" << endl;
        return 1;
    }
    return 0;
}