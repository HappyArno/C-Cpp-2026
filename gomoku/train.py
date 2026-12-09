from argparse import ArgumentParser, Namespace
from pathlib import Path

import numpy as np
import torch
import torch.nn.functional as F
from dataset import BLACK, EVAL_VALUE_MATE_UNKNOWN, WHITE, EvalKind
from torch import nn
from torch.utils.data import DataLoader, Dataset

SIZE = 15

SCALING_FACTOR = 1200
NORMAL_SCALE = 0.8
NORMAL_WEIGHT = 4.0
MATE_WEIGHT = 1.0


class GomokuDataset(Dataset):
    def __init__(self, file: Path):
        with np.load(file) as arrays:
            boards = arrays["boards"]
            eval_kinds = arrays["eval_kinds"]
            eval_values = arrays["eval_values"]
        mask = eval_kinds != EvalKind.NONE
        self.boards = boards[mask]
        eval_kinds = eval_kinds[mask]
        eval_values = eval_values[mask]
        normal = eval_kinds == EvalKind.NORMAL
        is_valid_mate = eval_values != EVAL_VALUE_MATE_UNKNOWN
        mate_positive = (eval_kinds == EvalKind.MATE_POSITIVE) & is_valid_mate
        mate_negative = (eval_kinds == EvalKind.MATE_NEGATIVE) & is_valid_mate
        self.targets = np.zeros(len(self.boards), dtype=np.float32)
        self.targets[normal] = NORMAL_SCALE * np.tanh(
            eval_values[normal] / SCALING_FACTOR
        )
        self.targets[mate_positive] = 0.9 + 0.4 / (4 + eval_values[mate_positive])
        self.targets[mate_negative] = -(0.9 + 0.4 / (4 + eval_values[mate_negative]))
        self.targets[(eval_kinds == EvalKind.MATE_POSITIVE) & ~is_valid_mate] = 0.9
        self.targets[(eval_kinds == EvalKind.MATE_NEGATIVE) & ~is_valid_mate] = -0.9
        self.weights = np.where(normal, NORMAL_WEIGHT, MATE_WEIGHT).astype(np.float32)

    def __len__(self):
        return len(self.boards)

    def __getitem__(self, index):
        board = self.boards[index].reshape(-1)
        black = board == BLACK
        white = board == WHITE
        black_turn = black.sum() == white.sum()
        x = np.empty(SIZE**2 * 2 + 2, dtype=np.float32)
        x[:-2:2] = black
        x[1:-2:2] = white
        x[-2] = black_turn
        x[-1] = not black_turn
        return (
            torch.from_numpy(x),
            self.targets[index],
            self.weights[index],
        )


class NNUEModel(nn.Module):
    def __init__(self):
        super().__init__()
        # 特征编码：[位置，黑/白]有子1/无子0 + 当前是否轮到黑 + 当前是否轮到白
        self.model = nn.Sequential(
            nn.Linear(SIZE**2 * 2 + 2, 128),
            nn.ReLU(),
            nn.Linear(128, 32),
            nn.ReLU(),
            nn.Linear(32, 1),
        )

    def forward(self, x):
        return self.model(x)


def train(model, dataloader, optimizer, device):
    model.train()
    for batch, (x, target, weight) in enumerate(dataloader):
        x = x.to(device)
        target = target.to(device)
        weight = weight.to(device)
        logits = model(x).squeeze(-1)
        pred = torch.tanh(logits)
        error = F.smooth_l1_loss(
            pred,
            target,
            beta=0.1,
            reduction="none",
        )
        loss = (error * weight).sum() / weight.sum()
        loss.backward()
        optimizer.step()
        optimizer.zero_grad()


@torch.no_grad()
def test(model, dataloader, device):
    model.eval()
    abs_error_sum = 0.0
    count = 0
    for x, target, _weight in dataloader:
        target = target.to(device)
        pred = torch.tanh(model(x.to(device)).squeeze(-1))
        abs_error_sum += (pred - target).abs().sum().item()
        count += target.numel()
    return abs_error_sum / count if count else float("nan")


def parse_args() -> Namespace:
    parser = ArgumentParser()
    parser.add_argument("--dataset", type=Path, required=True)
    parser.add_argument("--test", type=Path, default=None)
    parser.add_argument("--output", type=Path, default="model.pt")
    parser.add_argument("--epochs", type=int, default=30)
    parser.add_argument("--batch", type=int, default=100)
    parser.add_argument("--lr", type=float, default=1e-3)
    parser.add_argument("--device", type=str, default="cuda")
    return parser.parse_args()


def main():
    args = parse_args()
    model = NNUEModel().to(args.device)
    train_dataset = GomokuDataset(args.dataset)
    train_loader = DataLoader(train_dataset, batch_size=args.batch, shuffle=True)
    train_eval_loader = DataLoader(train_dataset, batch_size=args.batch)
    if args.test:
        test_dataset = GomokuDataset(args.test)
        test_loader = DataLoader(test_dataset, batch_size=args.batch)
    else:
        test_loader = None
    optimizer = torch.optim.AdamW(model.parameters(), lr=args.lr)
    for epoch in range(args.epochs):
        train(model, train_loader, optimizer, args.device)
        train_mae = test(model, train_eval_loader, args.device)
        if test_loader is not None:
            test_mae = test(model, test_loader, args.device)
        else:
            test_mae = None
        print(f"[Epoch {epoch + 1}] Train MAE: {train_mae}; Test MAE: {test_mae}")
    torch.save(model.state_dict(), args.output)


if __name__ == "__main__":
    main()


# python dataset.py --output 16k-r3-p4-n30k
# python merge.py --dir 16k-r3-p4-n30k
# python train.py --dataset 16k-r3-p4-n30k.npz --test test.npz
# python train.py --dataset 16k-r3-p4-n30k.npz --test test.npz --output model2.pt
