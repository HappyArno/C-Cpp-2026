# Reference: https://docs.pytorch.org/docs/2.15/user_guide/torch_compiler/torch.compiler_aot_inductor.html

from argparse import ArgumentParser, Namespace
from pathlib import Path

import torch
from train import NNUEModel


def parse_args() -> Namespace:
    parser = ArgumentParser()
    parser.add_argument("--input", type=Path, required=True)
    parser.add_argument("--output", type=Path, default=None)
    return parser.parse_args()


def main():
    args = parse_args()
    input: Path = args.input
    net = NNUEModel().cpu()
    net.load_state_dict(torch.load(input, map_location="cpu", weights_only=True))
    model = torch.nn.Sequential(net, torch.nn.Tanh()).eval()
    # model = net.eval()
    with torch.no_grad():
        exported = torch.export.export(
            model, (torch.zeros(1, 452, dtype=torch.float32),)
        )
        output = args.output if args.output else input.with_suffix(".pt2")
        # 这里需要将output从Path转换成str，不然会报错：
        # AssertionError: expected res == package_path, got model2.pt2 != model2.pt2
        torch._inductor.aoti_compile_and_package(exported, package_path=str(output))


if __name__ == "__main__":
    main()
