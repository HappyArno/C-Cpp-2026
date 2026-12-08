from argparse import ArgumentParser, Namespace
from pathlib import Path

import numpy as np
from dataset import EVAL_VALUE_MATE_UNKNOWN, EvalKind


def parse_args() -> Namespace:
    parser = ArgumentParser()
    parser.add_argument("--dataset", type=Path, required=True)
    return parser.parse_args()


def main():
    args = parse_args()
    dataset: Path = args.dataset
    with np.load(dataset) as arrays:
        # boards = arrays["boards"]
        eval_kinds = arrays["eval_kinds"]
        eval_values = arrays["eval_values"]
    if eval_kinds.size == 0:
        print("Empty dataset.")
        return
    # 按EvalKind统计
    counts = np.bincount(eval_kinds, minlength=len(EvalKind))
    eval_kinds_stats = {kind: int(counts[kind]) for kind in EvalKind}
    for kind, count in eval_kinds_stats.items():
        print(f"{kind.name}: {count} ({count / eval_kinds.size:.2%})")
    # NORMAL数据的均值、标准差和分位数
    normal_values = eval_values[eval_kinds == EvalKind.NORMAL]
    if normal_values.size > 0:
        print(f"Mean: {normal_values.mean()}")
        print(f"Std: {normal_values.std()}")
        q = [0, 1, 5, 25, 50, 75, 95, 99, 100]
        quantiles = np.percentile(normal_values, q)
        print("Quantiles:")
        for p, v in zip(q, quantiles):
            print(f"  {p:3}%: {v:9.2f}")
    else:
        print("No NORMAL samples.")
    # 总MATE数据和是否未知步数
    mate_mask = (eval_kinds == EvalKind.MATE_POSITIVE) | (
        eval_kinds == EvalKind.MATE_NEGATIVE
    )
    mate_count = int(mate_mask.sum())
    print(f"MATE_COUNT: {mate_count} ({mate_count / eval_kinds.size:.2%})")
    mate_unknown_count = int(
        (mate_mask & (eval_values == EVAL_VALUE_MATE_UNKNOWN)).sum()
    )
    if mate_count > 0:
        print(
            f"UNKNOWN_MATE_COUNT: {mate_unknown_count} ({mate_unknown_count / mate_count:.2%})"
        )
    else:
        print("UNKNOWN_MATE_COUNT: 0 (N/A)")


if __name__ == "__main__":
    main()
