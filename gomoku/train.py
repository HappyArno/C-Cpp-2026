"""训练并导出五子棋局面评估模型。

读取 dataset.py 生成的合并 NPZ 数据集，按根开局分组划分训练集与验证集。
训练采用 Adam 优化器及 Smooth L1 损失，保存验证集 MAE 最低的模型，
训练结束后导出供 C++ 引擎读取的权重。
"""

import json
import math
import struct
from argparse import ArgumentDefaultsHelpFormatter, ArgumentParser
from dataclasses import dataclass
from enum import IntEnum
from itertools import combinations, permutations, product
from pathlib import Path
from typing import NamedTuple

import numpy as np
import torch
from scipy.ndimage import maximum_filter
from scipy.sparse import csr_array, hstack, vstack
from torch import nn
from torch.nn import functional as F
from torch.utils.data import (
    BatchSampler,
    DataLoader,
    Dataset,
    RandomSampler,
    SequentialSampler,
)

# 下面是一大堆常量定义
SIZE = 15
CELLS = SIZE * SIZE
EMPTY = 0
BLACK = 1
WHITE = 2
WALL = 3
CELL_STATES = 4
WIN_LENGTH = 5
CANDIDATE_RADIUS = 2
DIRECTIONS = ((0, 1), (1, 0), (1, 1), (1, -1))
OFFSETS = tuple(i for i in range(1 - WIN_LENGTH, WIN_LENGTH) if i != 0)
LINE_COUNT = CELL_STATES ** len(OFFSETS)

WIN_GRADE = 9  # 成五的评级，也是最高评级
GRADES = range(WIN_GRADE + 1)  # 所有评级
TOP_PAIRS = tuple(
    (a, b) for a in GRADES for b in range(a + 1)
)  # 四方向评级组合中所有最高的两个评级的组合
COMBOS = tuple(
    (a, b, c, d) for a, b in TOP_PAIRS for c in range(b + 1) for d in range(c + 1)
)  # 所有四方向评级排序后的组合

COMBO_COUNT = len(COMBOS)  # 单方四方向评级组合个数 715
COMBO_ROWS = 2 * COMBO_COUNT  # 己方和对方四方向评级组合个数 1430
JOINT_ROWS = len(GRADES) ** 2  # 双方最强评级组合 100
THREATS = ("wins", "fours", "forks")  # 全局威胁特征
THREAT_ROWS = 2 * len(THREATS)  # 己方和对方全局威胁特征个数 6
INDEPENDENT_ROWS = JOINT_ROWS + THREAT_ROWS
FEATURE_COUNT = COMBO_ROWS + INDEPENDENT_ROWS  # 总特征维数 1536

SIDE_WIDTH = len(TOP_PAIRS) + len(GRADES) - 1  # 将715维单方四方向特征压缩为64维特征
BASIS_WIDTH = 2 * SIDE_WIDTH + INDEPENDENT_ROWS  # 总特征相应减少到 234
CHANNELS = 16  # 直接输入进网络的非直连列
TABLE_WIDTH = CHANNELS + 1  # 最后一列是直连分数
HIDDEN = 12  # 隐藏层宽度
LOCAL_SLOPE = 0.1  # Leaky ReLU 参数
ENCODER_STD = 0.045
HIDDEN_STD = 0.30
OUTPUT_STD = 0.11

# 教师分数及杀棋距离的映射
NORMAL_SCALE = 0.8
SCORE_SCALE = 1200
MATE_UNKNOWN = -1
MATE_BASE = 0.9
MATE_BONUS = 0.4
MATE_OFFSET = 4.0

# 训练默认值
ENCODE_CHUNK = 2048  # 编码的分块大小
BASIS_STATS_CHUNK = 8192  # 分块统计训练集的234维特征
MIN_BASIS_VARIANCE = 0.1  # 限制低方差特征的放大倍数，最大约为3.16
VALIDATION_RATE = 0.2
SEED = 42
EPOCHS = 24
BATCH_SIZE = 2048
LEARNING_RATE = 0.002
LOSS_BETA = 0.1
MAGIC = b"GLOCAL1\0"  # 文件头


class EvalKind(IntEnum):
    NONE = 0
    NORMAL = 1
    MATE_POSITIVE = 2
    MATE_NEGATIVE = 3


def parse_args(argv=None):
    parser = ArgumentParser(
        description=__doc__,
        formatter_class=ArgumentDefaultsHelpFormatter,
    )
    parser.add_argument(
        "--dataset", type=Path, default=Path("dataset.npz"), help="输入 NPZ 数据集路径"
    )
    parser.add_argument(
        "--output", type=Path, default=Path("model.pt"), help="PyTorch 模型参数保存路径"
    )
    parser.add_argument(
        "--export",
        type=Path,
        default=Path("model.lcl"),
        help="C++ 引擎模型权重导出路径",
    )
    parser.add_argument("--epochs", type=int, default=EPOCHS, help="训练轮数")
    parser.add_argument("--batch", type=int, default=BATCH_SIZE, help="批大小")
    parser.add_argument("--lr", type=float, default=LEARNING_RATE, help="学习率")
    parser.add_argument("--seed", type=int, default=SEED, help="随机种子")
    parser.add_argument(
        "--device",
        default="cuda" if torch.cuda.is_available() else "cpu",
        help="训练设备，例如 cpu、cuda 或 cuda:0；未指定时自动选择 CUDA 或 CPU",
    )
    args = parser.parse_args(argv)
    if (
        args.epochs <= 0
        or args.batch <= 0
        or args.lr <= 0
        or not math.isfinite(args.lr)
    ):
        parser.error("--epochs, --batch, and --lr must be finite positive numbers")
    if args.seed < 0:
        parser.error("--seed must be non-negative")
    return args


# 假设中心已落己子，去掉中心后，每个包含它的五格窗口还需检查四格
WINDOWS = tuple(
    frozenset(range(start, start + WIN_LENGTH - 1)) for start in range(WIN_LENGTH)
)


def shared_cells(groups, overlap):
    """统计所有集合对中，交集大小恰好等于overlap的交集所包含的不同位置数量"""
    shared = set()
    for left, right in combinations(groups, 2):
        common = left & right
        if len(common) == overlap:
            shared.update(common)
    return len(shared)


def analyze_line(cells, side):
    """
    为一个候选点同方向两边各延伸4个位置共8个位置的棋子状态评级
    cells表示同方向的8个位置，side表示评级视角，中心已假设落下己子
    下面的窗口包含中心，优先取满足条件的最高评级
    0: 没有任何未被对方封堵的窗口包含其他己方棋子，没有明显进攻基础
    1: 至少存在一个窗口，包含2颗己方棋子、3个空位，但不同窗口之间没有符合条件的共同延伸位置
    2: 存在包含2颗己方棋子的窗口，不同窗口的空位组合恰好有2个共同位置
    3: 存在包含2颗己方棋子的窗口，不同窗口的空位组合累计有3个或更多共同位置
    4: 至少存在一个窗口，包含3颗己方棋子、2个空位，但不同窗口的空位组合没有共同位置
    5: 存在包含3颗己方棋子的窗口，不同窗口的空位组合累计有1个共同位置
    6: 存在包含3颗己方棋子的窗口，不同窗口的空位组合累计有2个或更多共同位置
    7: 存在一个直接成五位置，即窗口包含4颗己方棋子和1个空位，且只有一个不同的成五位置
    8: 存在两个或更多不同的直接成五位置
    9: 已经形成五连，窗口包含5颗己方棋子
    另返回落子后同一方向不同的下一手成五点数，用于全局威胁统计
    """
    empty = {i for i, cell in enumerate(cells) if cell == EMPTY}
    blocked = {i for i, cell in enumerate(cells) if cell not in (EMPTY, side)}
    # 相邻窗口可能只缺同一个点，集合会自动去重
    # 存在对方棋子或边界就直接跳过这个窗口
    gaps = {w & empty for w in WINDOWS if w.isdisjoint(blocked)}
    # 判断成五点，每个只缺一格的集合恰好对应一个不同的成五点
    next_wins = sum(len(gap) == 1 for gap in gaps)
    # 同一着既能立即成五，又可能在另一个窗口造四，两个信息都要保留
    if frozenset() in gaps:
        return WIN_GRADE, next_wins
    if next_wins:
        return (8 if next_wins >= 2 else 7), next_wins
    # 判断不同的潜在进攻窗口之间是否存在共享的延伸位置
    # 三子窗口，落在两个不同空位对的交点上可造双威胁
    pairs = [gap for gap in gaps if len(gap) == 2]
    if pairs:
        return 4 + min(2, shared_cells(pairs, 1)), 0
    # 两子窗口，只有共享两个空位的窗口可以一起延伸
    triples = [gap for gap in gaps if len(gap) == 3]
    if triples:
        shared = shared_cells(triples, 2)
        if shared:
            return (3 if shared > 2 else 2), 0
        return 1, 0
    return 0, 0


class LineTable(NamedTuple):
    grade: np.ndarray
    next_wins: np.ndarray


def build_line_table(side):
    """构建65536种方向状态编码映射到其0~9评级及后续成五点数的查找表"""
    grade = np.empty(LINE_COUNT, dtype=np.uint8)
    next_wins = np.empty_like(grade)
    # product最后一格变化最快，与LINE_WEIGHTS的四进制位权同序
    for key, cells in enumerate(product(range(CELL_STATES), repeat=len(OFFSETS))):
        grade[key], next_wins[key] = analyze_line(cells, side)
    return LineTable(grade, next_wins)


def build_combo_lut():
    """构建10000种四方向评级排列映射到715种排序后的四方向评级组合编号的查找表"""
    lut = np.empty((len(GRADES),) * len(DIRECTIONS), dtype=np.uint16)
    for combo_id, levels in enumerate(COMBOS):
        for order in permutations(levels):
            lut[order] = combo_id
    return lut


def build_line_indices():
    """
    计算每个位置四个方向的邻格索引，形状为 (SIZE * SIZE, 4, len(OFFSETS))
    越界位置使用 SIZE * SIZE 作为标记，指向每盘额外附加的 WALL
    """
    indices = np.full((CELLS, len(DIRECTIONS), len(OFFSETS)), CELLS, dtype=np.int16)
    for point in range(CELLS):
        row, col = divmod(point, SIZE)
        for direction, (dr, dc) in enumerate(DIRECTIONS):
            for i, step in enumerate(OFFSETS):
                r, c = row + dr * step, col + dc * step
                if 0 <= r < SIZE and 0 <= c < SIZE:
                    indices[point, direction, i] = r * SIZE + c
    return indices


# 这些查找表只构建一次，全局共用
# current_player_view 将当前行棋方统一成黑方，所以黑方表对应己方
OWN_LINES = build_line_table(BLACK)
OPP_LINES = build_line_table(WHITE)
# 每个位置四个方向的邻格索引，按[一维展开位置索引][方向索引][偏移索引]访问
LINE_INDICES = build_line_indices()
# 同方向8位置状态编码的四进制位权，每格占2bit
LINE_WEIGHTS = CELL_STATES ** np.arange(len(OFFSETS) - 1, -1, -1, dtype=np.uint16)
# 10000种四方向评级排列映射到715种排序后的四方向评级组合编号的查找表
COMBO_LUT = build_combo_lut()
# 715种排序后的四方向评级组合编号映射到该组合中最佳评级的查找表
STRONGEST = np.array([levels[0] for levels in COMBOS], dtype=np.uint8)
# 翻转黑白子
SWAP_COLORS = np.array([EMPTY, WHITE, BLACK], dtype=np.uint8)


def current_player_view(boards):
    """将棋盘从按黑白方区分转换成按己方对方区分，同时展开成一维并在结尾添加WALL记号供LINE_INDICES出界索引使用"""
    flat = boards.reshape(len(boards), CELLS)
    black = np.count_nonzero(flat == BLACK, axis=1)
    white = np.count_nonzero(flat == WHITE, axis=1)
    white_turn = black == white + 1
    # 为展开的每个棋盘末尾追加边界值3，供越界邻格使用的索引SIZE*SIZE读取
    padded = np.full((len(boards), CELLS + 1), WALL, dtype=np.uint8)
    padded[:, :CELLS] = flat
    padded[white_turn, :CELLS] = SWAP_COLORS[flat[white_turn]]
    return padded


def candidate_lines(boards):
    """每个候选点返回所属棋盘编号，以及四个方向各自的查表键"""
    # 寻找周边空白候选点
    occupied = boards != EMPTY
    diameter = 2 * CANDIDATE_RADIUS + 1
    nearby = maximum_filter(occupied, size=(1, diameter, diameter), mode="constant")
    candidates = (nearby & ~occupied).reshape(len(boards), CELLS)
    # 第i个候选点所在批次为batch[i]，所在棋盘索引为point[i]
    batch, point = np.nonzero(candidates)
    padded = current_player_view(boards)
    neighbors = padded[
        batch[:, None, None], LINE_INDICES[point]
    ]  # [候选点, 方向, 邻格]
    return batch.astype(np.int32), neighbors @ LINE_WEIGHTS


class SideFeatures(NamedTuple):
    combo: np.ndarray  # 每个候选点的四方向组合编号
    strongest: np.ndarray  # 每个候选点的最高方向等级
    threats: np.ndarray  # 每张棋盘的三个威胁计数


def analyze_side(batch, keys, table: LineTable, batch_size):
    """获得一方每个候选点的四方向组合编码，并按棋盘汇总这一方的三种威胁"""
    horizontal, vertical, diagonal, anti_diagonal = table.grade[keys].T
    combo = COMBO_LUT[horizontal, vertical, diagonal, anti_diagonal]
    strongest = STRONGEST[combo]
    # 一条线上相同的成五点已去重。不同方向只在中心相交，可直接求和
    # 至少三子、至多两空的五格窗口里，每个空位都在候选半径2内
    # 例如横、竖各一个成五点时，最高评级是7，与单个冲四相同，但这里degree为2
    # 评级9只说明立即成五，此时其他窗口仍可能贡献后续成五点
    degree = table.next_wins[keys].sum(axis=1, dtype=np.uint8)

    def count(mask):
        return np.bincount(batch[mask], minlength=batch_size)

    # 三项按候选点计数，可以重叠
    threats = np.column_stack(
        (
            count(strongest == WIN_GRADE),  # 当前这手就能成五
            count(degree >= 1),  # 此手造出至少一个成五点
            count(degree >= 2),  # 此手造出至少两个不同成五点
        )
    ).astype(np.int16)
    return SideFeatures(combo, strongest, threats)


def encode_boards(boards: np.ndarray) -> csr_array:
    """
    将一批形状为 (B, 15, 15) 的局面处理成特征向量
    - 己方和对方对周边空点715种状态组合计数的稀疏数组(2*715=1430)
    - 双方最高方向评级的联合组合计数(10*10=100)
    - 六种全局威胁数量(6)
    一共1536维数据
    （注意前两种都是对每个空白候选点计数的结果）
    """
    boards = np.asarray(boards)
    n = len(boards)
    batch, keys = candidate_lines(boards)
    own: SideFeatures = analyze_side(batch, keys, OWN_LINES, n)
    opponent: SideFeatures = analyze_side(batch, keys, OPP_LINES, n)
    # 构建双方最高等级的联合特征，使用本组内的编号0~99
    joint = own.strongest * len(GRADES) + opponent.strongest
    # 每个候选点对三类直方图各贡献1次，CSR自动合并同一盘同一列的重复项
    ones = np.ones(len(batch), dtype=np.int16)

    # 将每个候选点对应的特征编号，转换成按照棋盘汇总的稀疏直方图
    def histogram(ids, width):
        # batch表示每个非零特征属于哪一张棋盘，ids表示它属于这一组的哪一列
        return csr_array((ones, (batch, ids)), shape=(n, width))

    # 将所有特征按列顺序拼接，最终返回CSR压缩稀疏行格式
    return hstack(
        (
            histogram(own.combo, COMBO_COUNT),
            histogram(opponent.combo, COMBO_COUNT),
            histogram(joint, JOINT_ROWS),
            csr_array(own.threats),
            csr_array(opponent.threats),
        ),
        format="csr",
    )


def make_targets(kinds, values):
    """NORMAL在±0.8以内，已知杀棋越近越接近±1，未知距离固定为±0.9。"""
    if not np.isin(
        kinds, (EvalKind.NORMAL, EvalKind.MATE_POSITIVE, EvalKind.MATE_NEGATIVE)
    ).all():
        raise ValueError("训练标签必须是 NORMAL、MATE_POSITIVE 或 MATE_NEGATIVE")
    if not np.isfinite(values).all():
        raise ValueError("标签中存在非有限值")
    normal = kinds == EvalKind.NORMAL
    known_mate = ~normal & (values != MATE_UNKNOWN)
    if (values[known_mate] < 0).any():
        raise ValueError("杀棋距离必须非负或为 -1")
    targets = np.full(len(values), MATE_BASE, dtype=np.float32)
    targets[normal] = NORMAL_SCALE * np.tanh(values[normal] / SCORE_SCALE)
    targets[known_mate] = MATE_BASE + MATE_BONUS / (MATE_OFFSET + values[known_mate])
    targets[kinds == EvalKind.MATE_NEGATIVE] *= -1
    return targets


def split_by_root(root_keys, seed):
    """只打乱不同的根局面，同一棵树下的样本全部归入同一组"""
    keys, group = np.unique(root_keys, return_inverse=True)
    if len(keys) < 2:
        raise ValueError("划分训练集和验证集至少需要两个有标签的 root_keys")
    n_valid = math.ceil(len(keys) * VALIDATION_RATE)
    held_out = np.random.default_rng(seed).permutation(len(keys))[:n_valid]
    valid = np.isin(group, held_out)
    return np.flatnonzero(~valid), np.flatnonzero(valid)


@dataclass
class GomokuDataset(Dataset):
    """只负责存储与索引，单个索引返回一个样本，索引列表一次切出整批"""

    counts: csr_array
    targets: np.ndarray
    kinds: np.ndarray

    def __len__(self):
        return len(self.targets)

    def __getitem__(self, rows):
        single = isinstance(rows, (int, np.integer))
        # 读取单个样本，只作为兼容性回退
        if single:
            rows = [rows]  # 兼容scipy还不支持一维稀疏数组的版本
        # 读取多个样本。只转换本批的非零元素，再展开为网络需要的连续 float32 张量。
        x = torch.from_numpy(self.counts[rows].astype(np.float32).toarray())
        y = torch.from_numpy(self.targets[rows])
        kinds = torch.from_numpy(self.kinds[rows])
        if single:
            return x[0], y[0], kinds[0]
        return x, y, kinds

    def loader(self, batch_size, shuffle=False):
        order = RandomSampler(self) if shuffle else SequentialSampler(self)
        batches = BatchSampler(order, batch_size, drop_last=False)
        # 每个“索引”已经是一批行号；关闭自动拼批，避免拆开CSR后再stack
        return DataLoader(self, sampler=batches, batch_size=None)

    def mean_counts(self):
        total = self.counts.sum(axis=0, dtype=np.int64)
        return torch.as_tensor(total / len(self), dtype=torch.float32)


def build_dataset(path: Path, seed: int) -> tuple[GomokuDataset, GomokuDataset]:
    with np.load(path, allow_pickle=False) as data:
        boards = data["boards"]
        kinds = data["eval_kinds"]
        values = data["eval_values"]
        # sample_types = data["sample_types"]
        roots = data["root_keys"]
    n = len(boards)
    if boards.shape != (n, SIZE, SIZE) or any(
        a.shape != (n,) for a in (kinds, values, roots)
    ):
        raise ValueError(
            f"NPZ 需要 [N, {SIZE}, {SIZE}] 的棋盘和三个长度为 N 的一维数组"
        )
    # 没有教师评价的样本不能当作0分平局
    labeled = kinds != EvalKind.NONE
    if not labeled.all():
        print(f"跳过 {n - labeled.sum()} 个无标签局面")
        boards, kinds, values, roots = (
            a[labeled] for a in (boards, kinds, values, roots)
        )
    # 构建targets
    targets = make_targets(kinds, values)
    train, valid = split_by_root(roots, seed)

    def encode_split(rows):
        # 分块构建counts，避免一次性展开整个数据集。
        chunks = [
            encode_boards(boards[rows[start : start + ENCODE_CHUNK]])
            for start in range(0, len(rows), ENCODE_CHUNK)
        ]
        return GomokuDataset(vstack(chunks, format="csr"), targets[rows], kinds[rows])

    return encode_split(train), encode_split(valid)


def build_basis() -> torch.Tensor:
    """
    构建把原始的1536维特征映射为234维的人工设计特征表示的矩阵
    按四方向特征组合最高的两个评级合并计数，同时保留非零评级的出现次数
    这里用basis生成权重表，再对局部通道做激活，最后才按局面计数汇总
    """
    # 构造四方向特征组合最高的两个评级的组合
    pair_id = {pair: i for i, pair in enumerate(TOP_PAIRS)}
    side = torch.zeros(COMBO_COUNT, SIDE_WIDTH, dtype=torch.float32)
    # 715种四方向组合
    for row, levels in enumerate(COMBOS):
        # 55列标记最强两方向的组合，另9列统计等级1~9各出现几次
        side[row, pair_id[levels[:2]]] = 1
        for level in levels:
            if level > 0:
                side[row, len(TOP_PAIRS) + level - 1] += 1
    # block_diag把两份单方描述分别放入各自的列中，两方的权重独立学习
    # 0~54    己方四方向组合对应的最高两方向组合
    # 55~63   己方等级1~9的出现次数
    # 64~118  对方四方向组合对应的最高两方向组合
    # 119~127 对方等级1~9的出现次数
    # 128~233 最后106个特征直接使用单位向量
    independent = torch.eye(INDEPENDENT_ROWS, dtype=torch.float32)
    # 使用分块对角矩阵拼接
    return torch.block_diag(side, side, independent)


RAW_BASIS = build_basis()


def compute_basis_scale(train_counts: csr_array) -> torch.Tensor:
    """按训练集上 counts @ RAW_BASIS 的各列方差计算缩放系数，减均值仍由forward完成"""
    n = train_counts.shape[0]
    if n == 0:
        raise ValueError("计算 basis 方差需要非空训练集")
    # 两个矩阵都很稀疏，每次只展开一小批局面的234维统计量
    sparse_basis = csr_array(RAW_BASIS.numpy())
    total = np.zeros(BASIS_WIDTH, dtype=np.float64)
    total_squared = np.zeros_like(total)
    for start in range(0, n, BASIS_STATS_CHUNK):
        batch = train_counts[start : start + BASIS_STATS_CHUNK]
        features = (batch @ sparse_basis).toarray().astype(np.float64)
        total += features.sum(axis=0)
        total_squared += (features**2).sum(axis=0)
    # Var(X) = E[X²] - E[X]²，每一列使用自己的缩放系数
    mean = total / n
    variance = total_squared / n - mean**2
    scale = 1 / np.sqrt(np.maximum(variance, MIN_BASIS_VARIANCE))
    return torch.from_numpy(scale.astype(np.float32))


class Model(nn.Module):
    def __init__(
        self, mean_counts: torch.Tensor, basis_scale: torch.Tensor | None = None
    ):
        super().__init__()
        # 只保存训练集的均值和234个缩放系数，不参与梯度更新
        if basis_scale is None:
            basis_scale = torch.ones(BASIS_WIDTH)
        self.register_buffer("mean_counts", mean_counts)
        self.register_buffer("basis_scale", basis_scale)
        # 缩放后的矩阵随模型一起移动到GPU，训练时每批直接复用
        self.register_buffer("basis", RAW_BASIS * basis_scale, persistent=False)
        self.register_load_state_dict_post_hook(self._restore_basis)
        self.encoder = nn.Linear(BASIS_WIDTH, TABLE_WIDTH, bias=False)
        self.bias = nn.Parameter(torch.zeros(TABLE_WIDTH))
        self.hidden = nn.Linear(CHANNELS, HIDDEN)
        self.output = nn.Linear(HIDDEN, 1)
        nn.init.normal_(self.encoder.weight, std=ENCODER_STD)
        nn.init.zeros_(self.encoder.weight[-1])  # 直连分数从零开始学习
        nn.init.normal_(self.hidden.weight, std=HIDDEN_STD)
        nn.init.zeros_(self.hidden.bias)
        nn.init.normal_(self.output.weight, std=OUTPUT_STD)
        nn.init.zeros_(self.output.bias)

    @staticmethod
    def _restore_basis(model, _):
        # load_state_dict 恢复缩放系数后，从原始矩阵重建，避免重复加载时叠加缩放
        model.basis = RAW_BASIS.to(model.basis_scale) * model.basis_scale

    def make_table(self) -> torch.Tensor:
        """每行对应一种特征，仅对双方棋型的隐藏通道做局部激活"""
        # 每一行描述一种特征，共享编码器把它映射为17个数
        table = self.encoder(self.basis)
        # 己方和对方各有715种组合，只对它们的前16个通道做局部激活
        # 余下100个双方组合和6个威胁计数保留原值
        local = table[:COMBO_ROWS, :CHANNELS]  # 修改视图会直接更新原表
        F.leaky_relu_(local, negative_slope=LOCAL_SLOPE)
        return table

    def forward(self, counts: torch.Tensor) -> torch.Tensor:
        # counts[b, i]表示第b个局面中第i种特征出现多少次
        table = self.make_table()  # [1536, 17]
        pooled = (counts - self.mean_counts) @ table + self.bias  # [B, 17]
        # 前 16 个数走神经网络，最后一个数直接加到最终分数上
        features, direct = pooled.split((CHANNELS, 1), dim=1)
        hidden = F.relu(self.hidden(F.relu(features)))
        score = direct + self.output(hidden)
        return torch.tanh(score.squeeze(-1))


def load_model(path: Path) -> Model:
    state = torch.load(path, map_location="cpu", weights_only=True)
    model = Model(torch.zeros(FEATURE_COUNT))
    model.load_state_dict(state)
    return model.eval()


@torch.inference_mode()
def export(model: Model, path: Path):
    # (counts - mean) @ table + bias 等于 counts @ table + adjusted_bias
    table = model.make_table()
    # 训练时先减均值，引擎只累加实际出现的特征，把减均值折入偏置
    adjusted_bias = model.bias - model.mean_counts @ table
    tensors = (
        table,
        adjusted_bias,
        model.hidden.weight.T,  # PyTorch存[输出, 输入]，引擎按[输入, 输出]读
        model.hidden.bias,
        model.output.weight,
        model.output.bias,
    )
    if not all(torch.isfinite(t).all() for t in tensors):
        raise ValueError("权重中有 NaN 或无穷大，取消导出")
    path.parent.mkdir(parents=True, exist_ok=True)
    with path.open("wb") as file:
        file.write(struct.pack("<8sII", MAGIC, FEATURE_COUNT, TABLE_WIDTH))
        for tensor in tensors:
            file.write(tensor.cpu().numpy().astype("<f4", copy=False).tobytes())


def train_epoch(model, batches, optimizer, loss_fn, device):
    model.train()
    total_error = torch.zeros((), device=device)
    samples = 0
    for counts, target, _ in batches:
        counts, target = counts.to(device), target.to(device)
        prediction = model(counts)
        loss = loss_fn(prediction, target)
        optimizer.zero_grad(set_to_none=True)
        loss.backward()
        optimizer.step()
        total_error += (prediction.detach() - target).abs().sum()
        samples += len(target)
    return total_error.item() / samples


@dataclass(frozen=True)
class Metrics:
    mae: float
    normal_mae: float | None
    mate_mae: float | None
    mate_sign: float | None


def metrics(prediction, target, kinds):
    """按样本统计指标"""
    error = (prediction - target).abs()
    normal = kinds == EvalKind.NORMAL
    mate = ~normal  # 数据加载阶段已排除NONE
    correct = (prediction[mate] * target[mate] > 0).float()

    def mean_or_none(x):
        return x.double().mean().item() if x.numel() else None

    return Metrics(
        mae=error.double().mean().item(),
        normal_mae=mean_or_none(error[normal]),
        mate_mae=mean_or_none(error[mate]),
        mate_sign=mean_or_none(correct),
    )


@torch.inference_mode()
def validate(model, batches, device):
    model.eval()
    predictions, targets, kinds = [], [], []
    for counts, target, kind in batches:
        predictions.append(model(counts.to(device)).cpu())
        targets.append(target)
        kinds.append(kind)
    return metrics(torch.cat(predictions), torch.cat(targets), torch.cat(kinds))


def report(epoch, train_mae, scores):
    print(
        json.dumps(
            {
                "epoch": epoch,
                "train_mae": train_mae,
                "val_mae": scores.mae,
                "normal_mae": scores.normal_mae,
                "mate_mae": scores.mate_mae,
                "mate_sign": scores.mate_sign,
            }
        ),
        flush=True,
    )


def main(argv=None):
    args = parse_args(argv)
    torch.manual_seed(args.seed)
    device = torch.device(args.device)

    train, valid = build_dataset(args.dataset, args.seed)
    train_batches = train.loader(args.batch, shuffle=True)
    valid_batches = valid.loader(args.batch)
    print("Dataset loaded", flush=True)

    # 只用训练集计算均值和缩放系数，验证时共用
    model = Model(train.mean_counts(), compute_basis_scale(train.counts)).to(device)
    optimizer = torch.optim.Adam(model.parameters(), lr=args.lr)
    loss_fn = nn.SmoothL1Loss(beta=LOSS_BETA)
    best_mae = math.inf
    args.output.parent.mkdir(parents=True, exist_ok=True)

    for epoch in range(1, args.epochs + 1):
        train_mae = train_epoch(model, train_batches, optimizer, loss_fn, device)
        scores = validate(model, valid_batches, device)
        if not math.isfinite(train_mae) or not math.isfinite(scores.mae):
            raise FloatingPointError(f"第 {epoch} 轮出现非有限误差")
        if scores.mae < best_mae:
            best_mae = scores.mae
            torch.save(model.state_dict(), args.output)
        report(epoch, train_mae, scores)

    # 训练结束后只导出一次，使用验证集MAE最低的那一轮
    export(load_model(args.output), args.export)


if __name__ == "__main__":
    main()
