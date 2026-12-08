import re
from argparse import ArgumentParser, Namespace
from pathlib import Path

import numpy as np


def parse_args() -> Namespace:
    parser = ArgumentParser()
    parser.add_argument("--dir", type=Path, required=True)
    return parser.parse_args()


def main():
    args = parse_args()
    dir: Path = args.dir
    if not dir.is_dir():
        raise RuntimeError(f"--dir must be an existing directory: {dir}")
    filename_pattern = re.compile(r"part-(\d+)-(\d+)\.npz")
    end = 0
    chunks = []
    for part in sorted(dir.glob("part-*-*.npz")):
        match = filename_pattern.fullmatch(part.name)
        if match is None:
            raise RuntimeError(f"Invalid filename: {part}")
        start, new_end = map(int, match.groups())
        if start != end:
            raise RuntimeError(f"The start didn't match the last end: {part}")
        end = new_end
        with np.load(part) as data:
            chunks.append(dict(data))
    arrays = {
        key: np.concatenate([chunk[key] for chunk in chunks]) for key in chunks[0]
    }
    output = Path(str(dir) + ".npz")
    np.savez_compressed(output, **arrays)


if __name__ == "__main__":
    main()
