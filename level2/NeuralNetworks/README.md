### 题目：数字识别 & 神经网络

### 要求：

1. 在一个8*8的点阵中绘制（模拟）手写的数字
1. 设计并训练一个神经网络，以识别手写的数字

### 参考：

[神经网络入门](http://blog.csdn.net/zzwu/article/details/574931)

### 我的答案

我之前就已经使用C++从零实现过一个简单的神经网络框架，并基于MNIST数据集实现了一个手写数字识别系统。该项目没有使用任何现有深度学习框架，而是仅依靠标准库自行实现了基础的线性代数支持、多种线性和非线性层、以及多种损失函数等内容。在此基础上，我实现了多层感知器(MLP)和卷积神经网络(CNN)两种模型来实现基于MNIST数据集的手写数字识别系统。项目链接：[C++ Neural Network - Demo](https://github.com/HappyArno/cppnn-demo)；或者也可以通过该文件夹下的子模块访问：[cppnn-demo](./cppnn-demo/)。

为了适配这个题目，我又在该项目的基础上写了一个基于UCI Optdigits数据集的8x8点阵版本的手写数字识别系统，详见[`main.cpp`](./main.cpp)。

### Dataset

This project includes the [Optical Recognition of Handwritten Digits](https://archive.ics.uci.edu/dataset/80/optical+recognition+of+handwritten+digits)
dataset by E. Alpaydin and C. Kaynak (1998), licensed under
[CC BY 4.0](https://creativecommons.org/licenses/by/4.0/).

The dataset is redistributed without modification.