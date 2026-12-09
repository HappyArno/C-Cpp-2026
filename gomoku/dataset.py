import hashlib
import json
import re
import subprocess
from argparse import ArgumentParser, BooleanOptionalAction, Namespace
from collections.abc import Sequence
from concurrent.futures import ThreadPoolExecutor
from contextlib import suppress
from enum import IntEnum
from pathlib import Path
from queue import Empty, Queue
from random import Random
from shutil import which
from threading import Lock, Thread
from time import monotonic

import numpy as np

Move = tuple[int, int]
Eval = int | str | None

SIZE = 15

EMPTY = 0
BLACK = 1
WHITE = 2

OK_REPLY = re.compile(r"OK(?:\s+.*)?")
MOVE_REPLY = re.compile(r"(\d+),\s*(\d+)")
ABOUT_REPLY = re.compile(r"name\s*=.*", re.IGNORECASE)
# 有Speed字段代表是最终搜索结果
RAPFI_SUMMARY = re.compile(
    r"MESSAGE\s+Speed\s+(?:.*?\|\s*)?Eval\s+([^\s|]+)\s*(?:\||$)"
)

OPENING_PLIES = 4
OPENING_RADIUS = 3


class EvalKind(IntEnum):
    NONE = 0
    NORMAL = 1
    MATE_POSITIVE = 2
    MATE_NEGATIVE = 3


EVAL_VALUE_UNUSED = 0
EVAL_VALUE_MATE_UNKNOWN = -1


# Reference: [Gomoku AI protocol](https://plastovicka.github.io/protocl2en.htm)
class PiskvorkProtocol:
    def __init__(
        self,
        executable: str | Path,
        args: Sequence[str],
        response_timeout: float = 60.0,
    ):
        executable = Path(executable).expanduser().resolve()
        self.response_timeout = response_timeout
        self.proc = subprocess.Popen(
            [str(executable), *args],
            cwd=executable.parent,
            stdin=subprocess.PIPE,
            stdout=subprocess.PIPE,
            text=True,
        )
        # 后台读取 stdout，调用方可限时等待下一行并重试探测。
        self._stdout_lines: Queue[str | None] = Queue()
        self._reader = Thread(target=self._read_stdout, daemon=True)
        self._reader.start()

    def _read_stdout(self):
        try:
            with self.proc.stdout as stdout:
                for line in stdout:
                    self._stdout_lines.put(line.strip())
        finally:
            self._stdout_lines.put(None)

    def send_line(self, command: str):
        self.proc.stdin.write(command + "\n")
        self.proc.stdin.flush()

    def receive_line(self, timeout: float) -> str:
        try:
            line = self._stdout_lines.get(timeout=timeout)
        except Empty:
            raise TimeoutError("Timed out waiting for engine output") from None
        if line is None:
            raise EOFError("Engine exited")
        return line

    def wait_for(self, pattern: re.Pattern[str], timeout: float | None = None):
        deadline = monotonic() + (self.response_timeout if timeout is None else timeout)
        messages = []
        while (remaining := deadline - monotonic()) > 0:
            line = self.receive_line(remaining)
            if line.startswith(("ERROR", "UNKNOWN")):
                raise RuntimeError(f"PiskvorkProtocol Error:{line}")
            if re.fullmatch(pattern, line):
                return line, messages
            messages.append(line)
        raise TimeoutError(f"Timed out waiting for {pattern.pattern!r}")

    def start(self, size: int = 15):
        self.send_line(f"START {size}")
        self.wait_for(OK_REPLY)

    def restart(self):
        self.send_line("RESTART")
        self.wait_for(OK_REPLY)

    def info(self, key: str, value):
        self.send_line(f"INFO {key} {value}")

    def board(self, stones) -> tuple[Move, list[str]]:
        self.send_line("BOARD")
        for x, y, player in stones:
            self.send_line(f"{x},{y},{player}")
        self.send_line("DONE")
        return self.receive_move()

    def receive_move(self) -> tuple[Move, list[str]]:
        line, messages = self.wait_for(MOVE_REPLY)
        x, y = map(int, line.split(","))
        return (x, y), messages

    def begin(self) -> tuple[Move, list[str]]:
        self.send_line("BEGIN")
        return self.receive_move()

    def turn(self, x: int, y: int) -> tuple[Move, list[str]]:
        self.send_line(f"TURN {x},{y}")
        return self.receive_move()

    def close(self):
        try:
            if self.proc.poll() is None:
                with suppress(BrokenPipeError):
                    self.send_line("END")
                try:
                    self.proc.wait(timeout=1)
                except subprocess.TimeoutExpired:
                    self.proc.kill()
                    self.proc.wait()
        finally:
            with suppress(BrokenPipeError):
                self.proc.stdin.close()
            self._reader.join(timeout=1)

    def __enter__(self):
        return self

    def __exit__(self, *_exc):
        self.close()


def extract_eval(messages: list[str]) -> Eval:
    """提取引擎评估：int表示估值(522/-522)，str表示强制胜负及其距离(+M3/-M2)，None表示未找到"""
    for line in reversed(messages):
        match = RAPFI_SUMMARY.match(line)
        if match:
            value = match[1]
            if re.fullmatch(r"[+-]?\d+", value):
                return int(value)
            if re.fullmatch(r"[+-]M(?:\d+|\*)", value):
                return value
            break
    return None


def moves_to_boards(
    moves: Sequence[Move],
) -> tuple[list[tuple[np.ndarray, Move]], np.ndarray]:
    # tuple[np.ndarray, Move]表示棋盘状态和下一步要下的棋，返回的是这个的列表以及最终的棋盘状态
    board = np.zeros((SIZE, SIZE), dtype=np.uint8)
    history = []
    side = BLACK
    for move in moves:
        history.append((board.copy(), move))
        if not (0 <= move[0] < SIZE and 0 <= move[1] < SIZE) or board[move] != EMPTY:
            raise RuntimeError("Invalid move")
        board[move] = side
        side = WHITE if side == BLACK else BLACK
    return history, board


def has_five(board: np.ndarray, move: Move, side: int) -> bool:
    for dx, dy in ((1, 0), (0, 1), (1, 1), (1, -1)):
        length = 1
        for sign in (-1, 1):
            step_x = sign * dx
            step_y = sign * dy
            x = move[0] + step_x
            y = move[1] + step_y
            while 0 <= x < SIZE and 0 <= y < SIZE and board[x, y] == side:
                length += 1
                if length >= 5:
                    return True
                x += step_x
                y += step_y
    return False


class RapfiEngine(PiskvorkProtocol):
    def __init__(self, executable: str | Path, timeout: int = 0, max_node: int = 30000):
        super().__init__(
            executable, [], response_timeout=max(60.0, timeout / 1000 + 15)
        )
        try:
            self.info("rule", 0)
            self.info("timeout_turn", timeout)
            self.info("timeout_match", 0)
            self.info("max_node", max_node)
            self.info(
                "thread_num", 1
            )  # 使用单线程搜索，不然可能导致搜索顺序不同无法复现
            self.start(SIZE)
        except BaseException:
            self.close()
            raise

    def restart(self):
        # 清空缓存置换表
        self.send_line("YXHASHCLEAR")
        super().restart()

    def receive_move(self) -> tuple[Move, list[str]]:
        reply = super().receive_move()
        # Rapfi 先输出坐标，再清除搜索忙标志。在此期间会忽略下一条 BOARD。
        # ABOUT 只查询引擎信息。收到 name=... 回复才继续，探测被忽略时限时重试。
        deadline = monotonic() + self.response_timeout
        while (remaining := deadline - monotonic()) > 0:
            self.send_line("ABOUT")
            try:
                self.wait_for(ABOUT_REPLY, timeout=min(0.05, remaining))
            except TimeoutError:
                continue
            return reply
        raise TimeoutError("Rapfi did not become ready after returning its move")

    def engine_turn(self, history: Sequence[Move]) -> tuple[Eval, Move]:
        stones = []
        own = len(history) % 2 == 0
        for x, y in history:
            stones.append((x, y, 1 if own else 2))
            own = not own
        move, messages = self.board(stones)
        eval = extract_eval(messages)
        return eval, move

    def play_game(
        self, moves: Sequence[Move]
    ) -> tuple[list[tuple[np.ndarray, Eval, Move]], np.ndarray]:
        # tuple[np.ndarray, Eval, Move]表示当前棋盘状态，当前棋盘评估，还有下一步要下的棋
        self.restart()
        history, board = moves_to_boards(moves)
        history = [(board, None, move) for board, move in history]
        side = BLACK if len(history) % 2 == 0 else WHITE
        for ply in range(len(history), SIZE**2):
            eval, move = self.engine_turn([move for _board, _eval, move in history])
            history.append((board.copy(), eval, move))
            if (
                not (0 <= move[0] < SIZE and 0 <= move[1] < SIZE)
                or board[move] != EMPTY
            ):
                raise RuntimeError("Invalid move")
            board[move] = side
            if has_five(board, move, side):
                break
            side = WHITE if side == BLACK else BLACK
        return history, board


def random_opening(
    rng: Random, plies: int = OPENING_PLIES, radius: int = OPENING_RADIUS
) -> list[Move]:
    center = SIZE // 2
    nearby_points = [
        (x, y)
        for x in range(center - radius, center + radius + 1)
        for y in range(center - radius, center + radius + 1)
        if (x, y) != (center, center)
    ]
    return [(center, center), *rng.sample(nearby_points, plies - 1)]


def run_openings(args: Namespace, openings: Sequence[Sequence[Move]]):
    boards = []
    eval_kinds = []
    eval_values = []
    mate_pattern = re.compile(r"([+-])M(\d+|\*)")
    with RapfiEngine(args.engine, args.timeout, args.max_node) as engine:
        for opening in openings:
            history, _ = engine.play_game(opening)
            for board, evaluation, _ in history:
                boards.append(board)
                if evaluation is None:
                    eval_kinds.append(EvalKind.NONE)
                    eval_values.append(EVAL_VALUE_UNUSED)
                elif isinstance(evaluation, int):
                    eval_kinds.append(EvalKind.NORMAL)
                    eval_values.append(evaluation)
                else:
                    match = mate_pattern.fullmatch(evaluation)
                    if match is None:
                        raise ValueError(f"Invalid mate evaluation {evaluation!r}")
                    sign, value = match.groups()
                    kind = (
                        EvalKind.MATE_POSITIVE
                        if sign == "+"
                        else EvalKind.MATE_NEGATIVE
                    )
                    eval_kinds.append(kind)
                    eval_values.append(
                        int(value) if value != "*" else EVAL_VALUE_MATE_UNKNOWN
                    )
    return {
        "boards": np.stack(boards),
        "eval_kinds": np.asarray(eval_kinds, dtype=np.uint8),
        "eval_values": np.asarray(eval_values, dtype=np.int32),
    }


def shard_settings(args: Namespace) -> dict:
    config = args.engine.with_name("config.toml")
    config_hash = None
    if config.is_file():
        with config.open("rb") as f:
            config_hash = hashlib.file_digest(f, "sha256").hexdigest()
    with args.engine.open("rb") as f:
        engine_sha256 = hashlib.file_digest(f, "sha256").hexdigest()
    settings = {
        "seed": args.seed,
        "timeout": args.timeout,
        "max_node": args.max_node,
        "opening_plies": args.opening_plies,
        "opening_radius": args.opening_radius,
        "engine_sha256": engine_sha256,
        "config_sha256": config_hash,
    }
    return settings


def save_npz(path: Path, arrays: dict):
    path.parent.mkdir(parents=True, exist_ok=True)
    tmp_path = path.with_suffix(".tmp")
    with tmp_path.open("wb") as f:
        np.savez_compressed(f, **arrays)
    tmp_path.replace(path)


def parse_args() -> Namespace:
    parser = ArgumentParser()
    parser.add_argument(
        "--engine", type=Path, default="./pbrain-rapfi-linux-clang-avx512vnni"
    )
    parser.add_argument(
        "--output",
        type=Path,
        default="dataset",
        help="Output NPZ file, or directory if sharding is enabled",
    )
    parser.add_argument(
        "--games",
        type=int,
        default=16384,
        help="Total number of games, including those in existing shards",
    )
    parser.add_argument(
        "--timeout",
        type=int,
        default=0,
        help="Time limit per move in milliseconds (0 for no time limit)",
    )
    parser.add_argument(
        "--max-node",
        type=int,
        default=30000,
        help="Node limit per move (0 for no node limit)",
    )
    parser.add_argument(
        "--seed", type=int, default=42, help="Random seed for opening generation"
    )
    parser.add_argument(
        "--workers",
        type=int,
        default=24,
        help="Maximum number of concurrent Rapfi processes",
    )
    parser.add_argument(
        "--shard",
        action=BooleanOptionalAction,
        default=False,
        help="Enable resumable NPZ sharding",
    )
    parser.add_argument(
        "--shard-size",
        type=int,
        default=512,
        help="Number of games per batch or shard (0 for automatic batching without sharding)",
    )
    parser.add_argument(
        "--opening-plies",
        type=int,
        default=OPENING_PLIES,
        help="Number of moves in each random opening",
    )
    parser.add_argument(
        "--opening-radius",
        type=int,
        default=OPENING_RADIUS,
        help="Half-width of the square sampling area centered on the board",
    )
    args = parser.parse_args()
    if args.games < 1 or args.workers < 1:
        parser.error("--games and --workers must be positive")
    if args.shard_size < 0:
        parser.error("--shard-size must be nonnegative")
    if args.shard and args.shard_size == 0:
        parser.error("--shard-size must be positive when --shard is enabled")
    if args.timeout < 0 or args.max_node < 0 or not (args.timeout or args.max_node):
        parser.error("Set a positive node or time limit")
    if not (1 <= args.opening_plies <= 8 and 1 <= args.opening_radius <= SIZE // 2):
        parser.error("Use 1 to 8 opening plies and a radius from 1 to 7")
    args.engine = Path(which(args.engine) or args.engine).expanduser().resolve()
    if not args.engine.is_file():
        parser.error(f"Rapfi executable not found: {args.engine}")
    return args


def main():
    args = parse_args()
    rng = Random(args.seed)
    if args.shard:
        args.output.mkdir(parents=True, exist_ok=True)
        setting = shard_settings(args)
        setting_path = args.output / "setting.json"
        if setting_path.exists():
            with setting_path.open(encoding="utf-8") as f:
                old_setting = json.load(f)
            if old_setting != setting:
                raise RuntimeError(f"Settings differ in {setting_path}")
        else:
            with setting_path.open("w", encoding="utf-8") as f:
                json.dump(setting, f)
        parts = {
            (first, min(first + args.shard_size, args.games)): None
            for first in range(0, args.games, args.shard_size)
        }
        filename_pattern = re.compile(r"part-(\d+)-(\d+)\.npz")
        for path in args.output.glob("part-*-*.npz"):
            match = filename_pattern.fullmatch(path.name)
            start, end = map(int, match.groups())
            if (start, end) in parts:
                del parts[(start, end)]
            else:
                raise RuntimeError(f"Shard differ: {path}")
        jobs = [
            (start, end, args.output / f"part-{start:08d}-{end:08d}.npz")
            for start, end in parts
        ]
    else:
        if args.shard_size:
            batch_size = args.shard_size
        else:
            # batch_size = (args.games + args.workers - 1) // args.workers
            target_batches = args.workers * 8
            batch_size = (args.games + target_batches - 1) // target_batches
        jobs = [
            (first, min(first + batch_size, args.games), None)
            for first in range(0, args.games, batch_size)
        ]

    openings = [
        random_opening(rng, args.opening_plies, args.opening_radius)
        for _ in range(args.games)
    ]
    print_lock = Lock()

    def run_batch(job: tuple[int, int, Path | None]) -> tuple[int, int, dict | None]:
        start, end, output = job
        arrays = run_openings(args, openings[start:end])
        if output is not None:
            save_npz(output, arrays)
        with print_lock:
            print(f"Complete {start}-{end}", flush=True)
        return start, end, arrays if not args.shard else None

    chunks = []
    with ThreadPoolExecutor(max_workers=args.workers) as pool:
        for start, end, arrays in pool.map(run_batch, jobs):
            if not args.shard:
                chunks.append(arrays)
    if not args.shard:
        arrays = (
            chunks[0]
            if len(chunks) == 1
            else {
                key: np.concatenate([chunk[key] for chunk in chunks])
                for key in chunks[0]
            }
        )
        output = (
            args.output
            if args.output.suffix == ".npz"
            else Path(str(args.output) + ".npz")
        )
        save_npz(output, arrays)


if __name__ == "__main__":
    main()
