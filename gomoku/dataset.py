"""使用 Rapfi 教师引擎生成带评价标签的五子棋局面数据集。

通过多个开局采样树收集普通、战术和偏差局面，以当前行棋方的评价为标签。
默认输出 dataset.npz，并在 dataset.parts/ 中保留每棵树的检查点，
dataset.openings.json 中保存开局生成进度；使用相同采样配置可断点续跑。
使用 --shard 时只保存分片，不生成合并后的 NPZ 文件。

NPZ 数据格式（N 为样本数）：
- boards: (N, 15, 15)，uint8，0/1/2 分别表示空格、黑棋、白棋。
- eval_kinds: (N,)，uint8，0/1/2/3 分别表示无标签、普通评价、强制胜、强制负。
- eval_values: (N,)，int32，普通评价为教师分数，强制胜负为距离（-1 表示未知）。
- root_ids: (N,)，int64，样本所属采样树的编号。
- root_keys: (N,)，S64，根开局对称规范化后棋盘的 SHA-256 十六进制摘要。
- sample_types: (N,)，uint8，0/1/2 分别表示普通、战术和偏差样本。

无有效评价的局面不会写入训练样本。默认对旋转和镜像等价的局面去重，
重复样本优先保留战术标签，其次为偏差标签和普通标签。
"""

import errno
import hashlib
import json
import re
import signal
import subprocess
import sys
from argparse import (
    ArgumentDefaultsHelpFormatter,
    ArgumentParser,
    BooleanOptionalAction,
    Namespace,
)
from collections import deque
from collections.abc import Sequence
from concurrent.futures import ThreadPoolExecutor
from contextlib import suppress
from dataclasses import dataclass
from enum import IntEnum
from functools import wraps
from pathlib import Path
from queue import Empty, Queue
from random import Random
from shutil import which
from threading import Lock, Thread
from time import monotonic, sleep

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

FIRST_RADIUS = 2
MAX_NODE = 100000


class EngineProcessError(EOFError):
    """Recoverable child-process failure; distinct from protocol/label errors."""


class IncompleteEvaluationError(RuntimeError):
    """The engine finished a query without a usable score/complete MultiPV."""

    def __init__(self, message, messages=()):
        super().__init__(message)
        self.messages = list(messages)[-12:]


class UnlabeledPositionError(RuntimeError):
    """A position remained unlabelled after bounded, deterministic extra searches."""

    def __init__(self, history, count, attempts, messages):
        super().__init__("Rapfi still has no usable evaluation after extra searches")
        self.record = {
            "history": [[int(x), int(y)] for x, y in history],
            "candidates": int(count),
            "attempts": list(attempts),
            "messages": list(messages)[-12:],
        }


class EvalKind(IntEnum):
    NONE = 0
    NORMAL = 1
    MATE_POSITIVE = 2
    MATE_NEGATIVE = 3


class SampleType(IntEnum):
    NORMAL = 0
    TACTICAL = 1
    DEVIATION = 2


EVAL_VALUE_MATE_UNKNOWN = -1


@dataclass(frozen=True)
class Candidate:
    move: Move
    evaluation: int | str


@dataclass(frozen=True)
class Analysis:
    evaluation: int | str
    best_move: Move
    candidates: tuple[Candidate, ...]


def parse_eval(token: str) -> Eval:
    if re.fullmatch(r"[+-]?\d+", token):
        return int(token)
    if re.fullmatch(r"[+-]M(?:\d+|\*)", token):
        return token
    return None


def extract_candidates(messages: Sequence[str]) -> list[Candidate]:
    """从引擎消息中提取使用INFO SHOW_DETAIL 2给出的MultiPV"""
    rounds: dict[int, dict[int, tuple[int, Candidate]]] = {}
    current: dict[str, str] | None = None
    for line in messages:
        if not line.startswith("INFO "):
            continue
        fields = line.split(maxsplit=2)
        if len(fields) < 3:
            continue
        _, key, value = fields
        if key == "PV" and value != "DONE":
            if value.isdigit():
                current = {"PV": value}
        elif key == "PV" and value == "DONE":
            if current is None:
                continue
            evaluation = parse_eval(current.get("EVAL", ""))
            move_match = re.match(r"\s*(\d+),\s*(\d+)", current.get("BESTLINE", ""))
            if evaluation is not None and move_match:
                move = tuple(map(int, move_match.groups()))
                depth = int(current.get("DEPTH", "0"))
                rank = int(current["PV"])
                num_pv = int(current.get("NUMPV", "1"))
                rounds.setdefault(depth, {})[rank] = (
                    num_pv,
                    Candidate(move, evaluation),
                )
            current = None
        elif current is not None:
            current[key] = value
    for depth in sorted(rounds, reverse=True):
        records = rounds[depth]
        if 0 not in records:
            continue
        expected = records[0][0]
        if expected > 0 and all(
            rank in records and records[rank][0] == expected for rank in range(expected)
        ):
            return [records[rank][1] for rank in range(expected)]
    if rounds:
        raise IncompleteEvaluationError("MultiPV没有完成一整轮候选搜索", messages)
    return []


def extract_eval(messages: list[str]) -> Eval:
    """从引擎消息中提取引擎评估：int表示估值([-]<number>)，str表示强制胜负及其距离(<+/->M<number>)，None表示未找到"""
    for line in reversed(messages):
        match = RAPFI_SUMMARY.match(line)
        if match:
            value = match[1]
            return parse_eval(value)
    return None


def board_from_moves(moves: Sequence[Move]) -> np.ndarray:
    board = np.zeros((SIZE, SIZE), dtype=np.uint8)
    for ply, move in enumerate(moves):
        x, y = move
        if not (0 <= x < SIZE and 0 <= y < SIZE) or board[move] != EMPTY:
            raise ValueError(f"Invalid move {move}")
        board[move] = BLACK if ply % 2 == 0 else WHITE
    return board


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


class RapfiEngine:
    def __init__(
        self, executable: str | Path, timeout: int = 0, max_node: int = MAX_NODE
    ):
        executable = Path(executable).expanduser().resolve()
        self.executable = executable
        self.max_node, self.timeout = max_node, timeout
        self.response_timeout = max(60.0, timeout / 1000 + 15)
        self._closed = False
        self._stderr_tail = deque(maxlen=32)
        self._stderr_lock = Lock()
        self._stdout_tail = deque(maxlen=12)
        self._stdout_lock = Lock()
        self._stdout_lines: Queue[str | None] = Queue()
        # 启动引擎
        self.proc = subprocess.Popen(
            [str(executable)],
            cwd=executable.parent,
            stdin=subprocess.PIPE,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            text=True,
            encoding="utf-8",
            errors="replace",
        )
        self._reader = Thread(target=self._read_stdout, daemon=True)
        self._stderr_reader = Thread(target=self._read_stderr, daemon=True)
        try:
            self._reader.start()
            self._stderr_reader.start()
            options = {
                "rule": 0,
                "timeout_turn": timeout,
                "timeout_match": 0,
                "max_node": max_node,
                "thread_num": 1,
                "show_detail": 2,
                "pondering": 0,
            }
            for key, value in options.items():
                self.send_line(f"INFO {key} {value}")
            self.send_line(f"START {SIZE}")
            self.wait_for(OK_REPLY)
        except (EngineProcessError, TimeoutError) as exc:
            self.close()
            raise EngineProcessError(
                "Rapfi startup failed: " + self.failure_details()
            ) from exc
        except BaseException:
            self.close()
            raise

    def _read_stdout(self):
        try:
            for line in self.proc.stdout:
                line = line.strip()
                with self._stdout_lock:
                    self._stdout_tail.append(line[-2000:])
                self._stdout_lines.put(line)
        except (OSError, ValueError):
            pass  # Owner closes the pipes only after waiting for the process.
        finally:
            self._stdout_lines.put(None)

    def _read_stderr(self):
        try:
            for line in self.proc.stderr:
                with self._stderr_lock:
                    self._stderr_tail.append(line.rstrip()[-2000:])
        except (OSError, ValueError):
            pass

    def failure_details(self) -> str:
        code = self.proc.poll()
        if code is None:
            with suppress(subprocess.TimeoutExpired):
                code = self.proc.wait(timeout=0.15)
        if code is not None:
            self._stderr_reader.join(timeout=0.2)
        status = "running" if code is None else str(code)
        if code is not None and code < 0:
            with suppress(ValueError):
                status += f" ({signal.Signals(-code).name})"
        with self._stderr_lock:
            stderr = "\n".join(self._stderr_tail) or "(empty)"
        with self._stdout_lock:
            stdout = "\n".join(self._stdout_tail) or "(empty)"
        return (
            f"executable={self.executable}, pid={self.proc.pid}, exit={status}\n"
            f"stderr tail:\n{stderr}\nstdout tail:\n{stdout}"
        )

    def send_line(self, command: str):
        try:
            self.proc.stdin.write(command + "\n")
            self.proc.stdin.flush()
        except (BrokenPipeError, ConnectionResetError) as exc:
            raise EngineProcessError(
                "Rapfi input pipe closed: " + self.failure_details()
            ) from exc

    def receive_line(self, timeout: float) -> str:
        try:
            line = self._stdout_lines.get(timeout=timeout)
        except Empty:
            raise TimeoutError(
                "Timed out waiting for Rapfi output: " + self.failure_details()
            ) from None
        if line is None:
            raise EngineProcessError(
                "Rapfi output pipe closed: " + self.failure_details()
            )
        return line

    def wait_for(self, pattern: re.Pattern[str], timeout: float | None = None):
        deadline = monotonic() + (self.response_timeout if timeout is None else timeout)
        messages = []
        while (remaining := deadline - monotonic()) > 0:
            line = self.receive_line(remaining)
            if line.startswith(("ERROR", "UNKNOWN")):
                raise RuntimeError(f"Rapfi protocol error:{line}")
            if re.fullmatch(pattern, line):
                return line, messages
            messages.append(line)
        raise TimeoutError(f"Timed out waiting for {pattern.pattern!r}")

    def restart(self):
        self.send_line("YXHASHCLEAR")
        self.send_line("RESTART")
        self.wait_for(OK_REPLY)

    def set_search_limits(self, max_node: int, timeout: int):
        self.max_node, self.timeout = max_node, timeout
        self.send_line(f"INFO max_node {max_node}")
        self.send_line(f"INFO timeout_turn {timeout}")
        self.response_timeout = max(60.0, timeout / 1000 + 15)

    def nbest(self, stones, count: int) -> tuple[Move, list[str]]:
        self.send_line(
            "YXBOARD"
        )  # BOARD命令会立刻开始单候选搜索，YXBOARD命令只会装载局面
        for x, y, player in stones:
            self.send_line(f"{x},{y},{player}")
        self.send_line("DONE")
        self.send_line(f"YXNBEST {count}")
        return self.receive_move()

    def receive_move(self) -> tuple[Move, list[str]]:
        line, messages = self.wait_for(MOVE_REPLY)
        x, y = map(int, line.split(","))
        reply = (x, y), messages
        # Rapfi先输出坐标，再清除搜索忙标志，在此期间会忽略下一条BOARD，所以使用ABOUT探测是否就绪
        deadline = monotonic() + self.response_timeout
        while (remaining := deadline - monotonic()) > 0:
            self.send_line("ABOUT")
            try:
                self.wait_for(ABOUT_REPLY, timeout=min(0.05, remaining))
            except TimeoutError:
                continue
            return reply
        raise TimeoutError("Rapfi did not become ready after returning its move")

    def analyze(self, history: Sequence[Move], count: int = 4) -> Analysis:
        base_nodes, base_timeout = self.max_node, self.timeout
        attempts, messages, adjusted = [], [], False
        factors = (1, 4, 16, 64) if base_nodes or base_timeout else (1,)
        try:
            for factor in factors:
                nodes, timeout = base_nodes * factor, base_timeout * factor
                if factor != 1:
                    adjusted = True
                    self.set_search_limits(nodes, timeout)
                    print(
                        f"Rapfi: supplementary search at ply={len(history)}, "
                        f"MultiPV={count}, max_node={nodes}, timeout={timeout}ms",
                        file=sys.stderr,
                        flush=True,
                    )
                try:
                    return self._analyze_once(history, count)
                except IncompleteEvaluationError as exc:
                    messages = exc.messages
                    attempts.append(
                        {"max_node": nodes, "timeout": timeout, "reason": str(exc)}
                    )
            raise UnlabeledPositionError(history, count, attempts, messages)
        finally:
            if adjusted:
                self.set_search_limits(base_nodes, base_timeout)

    def _analyze_once(self, history: Sequence[Move], count: int = 4) -> Analysis:
        own = len(history) % 2 == 0
        stones = []
        for x, y in history:
            stones.append((x, y, 1 if own else 2))
            own = not own
        move, messages = self.nbest(stones, count)
        candidates = extract_candidates(messages)
        evaluation = extract_eval(messages)
        if evaluation is None:
            # 快速成五/唯一走法可能没有最终Speed汇总，详细PV仍有估值
            matching = [c for c in candidates if c.move == move]
            if matching:
                evaluation = matching[0].evaluation
        if evaluation is None:
            board = board_from_moves(history)
            side = BLACK if len(history) % 2 == 0 else WHITE
            if 0 <= move[0] < SIZE and 0 <= move[1] < SIZE and board[move] == EMPTY:
                board[move] = side
                if has_five(board, move, side):
                    evaluation = "+M1"
        if evaluation is None:
            if any("VAL_NONE" in line for line in messages):
                raise IncompleteEvaluationError("Rapfi returned VAL_NONE", messages)
            raise RuntimeError("Rapfi 未给出可用估值：\n" + "\n".join(messages[-12:]))
        if not candidates:
            # 禁止悄悄退化成只走最佳点的采样器
            if isinstance(evaluation, int) and count > 1:
                raise RuntimeError("未收到INFO PV/BESTLINE候选")
            candidates = [Candidate(move, evaluation)]
        candidates = [Candidate(move, evaluation)] + [
            c for c in candidates if c.move != move
        ]
        return Analysis(evaluation, move, tuple(candidates[:count]))

    def close(self):
        if self._closed:
            return
        self._closed = True
        try:
            if self.proc.poll() is None:
                with suppress(BrokenPipeError, OSError, ValueError):
                    self.proc.stdin.write("END\n")
                    self.proc.stdin.flush()
                try:
                    self.proc.wait(timeout=1)
                except subprocess.TimeoutExpired:
                    with suppress(ProcessLookupError):
                        self.proc.kill()
                    self.proc.wait()
        finally:
            with suppress(OSError, ValueError):
                self.proc.stdin.close()
            if self._reader.ident is not None:
                self._reader.join(timeout=1)
            if self._stderr_reader.ident is not None:
                self._stderr_reader.join(timeout=1)
            for stream in (self.proc.stdout, self.proc.stderr):
                with suppress(OSError, ValueError):
                    stream.close()

    def __enter__(self):
        return self

    def __exit__(self, *_exc):
        self.close()


def retry_engine_task(function):
    """失败时从相同种子重跑整个任务"""

    @wraps(function)
    def run(args, *job_args, **kwargs):
        tries = getattr(args, "engine_retries", 2) + 1
        for attempt in range(tries):
            try:
                return function(args, *job_args, **kwargs)
            except (EngineProcessError, TimeoutError, BrokenPipeError, OSError) as exc:
                recoverable = isinstance(
                    exc, (EngineProcessError, TimeoutError, BrokenPipeError)
                ) or getattr(exc, "errno", None) in (errno.EAGAIN, errno.ENOMEM)
                if not recoverable:
                    raise
                name = (
                    f"{function.__name__} {job_args[0]}"
                    if job_args
                    else function.__name__
                )
                if attempt + 1 == tries:
                    raise EngineProcessError(
                        f"{name} failed after {tries} attempts; "
                        "completed checkpoints are preserved.\n" + str(exc)
                    ) from exc
                print(
                    f"{name}: engine failure, retry {attempt + 1}/{tries - 1} "
                    "from a fresh process and the same seed.\n" + str(exc),
                    file=sys.stderr,
                    flush=True,
                )
                sleep(min(0.25 * (2**attempt), 2.0))

    return run


def random_first_move(rng: Random, radius: int = FIRST_RADIUS) -> Move:
    center = SIZE // 2
    return (
        rng.randint(center - radius, center + radius),
        rng.randint(center - radius, center + radius),
    )


def board_key(board: np.ndarray, symmetry: bool = True) -> bytes:
    if not symmetry:
        return board.tobytes()
    return min(
        view.tobytes()
        for rotation in range(4)
        for rotated in (np.rot90(board, rotation),)
        for view in (rotated, rotated[:, ::-1])
    )


def encode_eval(evaluation: int | str) -> tuple[EvalKind, int]:
    if isinstance(evaluation, int):
        return EvalKind.NORMAL, evaluation
    match = re.fullmatch(r"([+-])M(\d+|\*)", evaluation)
    if not match:
        raise ValueError(f"Invalid evaluation: {evaluation!r}")
    sign, distance = match.groups()
    kind = EvalKind.MATE_POSITIVE if sign == "+" else EvalKind.MATE_NEGATIVE
    return kind, int(distance) if distance != "*" else EVAL_VALUE_MATE_UNKNOWN


# 每个五格窗口包含一条可能的连五
FIVE_WINDOWS = np.asarray(
    [
        [(x + k * dx) * SIZE + y + k * dy for k in range(5)]
        for dx, dy in ((1, 0), (0, 1), (1, 1), (1, -1))
        for x in range(SIZE)
        for y in range(SIZE)
        if 0 <= x + 4 * dx < SIZE and 0 <= y + 4 * dy < SIZE
    ],
    dtype=np.int32,
)


def nearby_moves(board: np.ndarray, radius: int = 2) -> list[Move]:
    moves = set()
    for x, y in np.argwhere(board != EMPTY):
        for i in range(max(0, int(x) - radius), min(SIZE, int(x) + radius + 1)):
            for j in range(max(0, int(y) - radius), min(SIZE, int(y) + radius + 1)):
                if board[i, j] == EMPTY:
                    moves.add((i, j))
    return sorted(moves)


def threat_moves(board: np.ndarray, stones: int = 4) -> dict[int, set[Move]]:
    """返回所有五格窗口中已有stones个子、其余为空的补点"""
    windows = board.reshape(-1)[FIVE_WINDOWS]
    empty = windows == EMPTY
    empty_count = empty.sum(axis=1)
    result = {}
    for side in (BLACK, WHITE):
        selected = ((windows == side).sum(axis=1) == stones) & (
            empty_count == 5 - stones
        )
        cells = FIVE_WINDOWS[selected][empty[selected]]
        result[side] = {divmod(int(cell), SIZE) for cell in cells}
    return result


def empty_arrays() -> dict[str, np.ndarray]:
    return {
        "boards": np.empty((0, SIZE, SIZE), dtype=np.uint8),
        "eval_kinds": np.empty(0, dtype=np.uint8),
        "eval_values": np.empty(0, dtype=np.int32),
        "root_ids": np.empty(0, dtype=np.int64),
        "root_keys": np.empty(0, dtype="S64"),
        "sample_types": np.empty(0, dtype=np.uint8),
    }


def source_priority(source: int) -> int:
    return {
        int(SampleType.NORMAL): 0,
        int(SampleType.DEVIATION): 1,
        int(SampleType.TACTICAL): 2,
    }[int(source)]


def deduplicate_samples(arrays: dict, symmetry: bool = True) -> dict:
    """去重，保留首个来源的root归属，重复局面优先采用强化搜索的战术标签"""
    owners, keep = {}, []
    for i, board in enumerate(arrays["boards"]):
        key = board_key(board, symmetry)
        previous = owners.get(key)
        if previous is None:
            owners[key] = i
            keep.append(i)
        elif source_priority(arrays["sample_types"][i]) > source_priority(
            arrays["sample_types"][previous]
        ):
            for field in ("eval_kinds", "eval_values", "sample_types"):
                arrays[field][previous] = arrays[field][i]
    indices = np.asarray(keep, dtype=np.int64)
    return {key: value[indices] for key, value in arrays.items()}


def merge_samples(chunks: Sequence[dict], symmetry: bool = True) -> dict:
    if not chunks:
        return empty_arrays()
    arrays = {
        key: np.concatenate([chunk[key] for chunk in chunks]) for key in chunks[0]
    }
    return deduplicate_samples(arrays, symmetry)


class PositionSampler:
    """
    从一个指定开局出发，使用Rapfi生成带估值标签的棋盘局面：
    1. 前期展开：通过DFS遍历Rapfi MultiPV返回的普通估值候选走法，直到达到指定展开手数，将边界局面加入frontier
    2. 随机续弈：轮流从打乱后的frontier中选取局面，每一步从普通估值候选走法中等概率随机选择，直到达到最大手数或无法继续
    3. MATE 采样：对强制胜负分支沿最佳走法继续采集少量局面，限制普通采样路径中的MATE样本数量，避免数据失衡
    4. 战术采样：以一定概率检测双方的潜在威胁，选取最佳应对、防守、做杀及漏防等走法进行额外分支采样，并使用更高搜索预算获取标签
    5. 偏差采样：以一定概率从已有棋子附近随机选取Rapfi候选列表之外的走法，对产生的子局面进行评估，以增加非最佳走法样本的多样性
    所有样本均使用Rapfi对当前行棋方的局面估值作为标签
    搜索结果可缓存复用，样本支持旋转和镜像去重，重复局面优先保留TACTICAL>DEVIATION>NORMAL来源的标签
    """

    def __init__(self, engine, args: Namespace, rng: Random, root_id: int):
        self.engine, self.args, self.rng, self.root_id = engine, args, rng, root_id
        # 缓存保留原始坐标、搜索强度和MultiPV宽度，不能复用对称局面的落点
        self.cache: dict[tuple[bytes, bool, int], Analysis] = {}
        self.unlabeled: dict[tuple[bytes, bool, int], dict] = {}
        self.seen: dict[bytes, int] = {}
        self.extras_seen: set[bytes] = set()
        self.boards, self.kinds, self.values, self.types = [], [], [], []
        self.queries = 0

    def analyze(self, history, board, *, strong=False, label_only=False) -> Analysis:
        count = 1 if label_only else self.args.candidates
        key = board.tobytes(), strong, count
        if key in self.unlabeled:
            record = self.unlabeled[key]
            raise UnlabeledPositionError(
                record["history"], count, record["attempts"], record["messages"]
            )
        if key not in self.cache:
            if strong:
                self.engine.set_search_limits(
                    self.args.max_node * self.args.label_multiplier,
                    self.args.timeout * self.args.label_multiplier,
                )
            try:
                result = self.engine.analyze(history, count)
            except UnlabeledPositionError as exc:
                self.unlabeled[key] = dict(
                    exc.record, root_id=self.root_id, strong=strong
                )
                print(
                    f"Tree {self.root_id}: skipping an unlabelled query at ply={len(history)}, "
                    f"MultiPV={count}, after {len(exc.record['attempts'])} budgets; "
                    "no training label is written",
                    file=sys.stderr,
                    flush=True,
                )
                raise
            finally:
                if strong:
                    self.engine.set_search_limits(self.args.max_node, self.args.timeout)
            moves = set()
            for candidate in result.candidates:
                x, y = candidate.move
                if not (0 <= x < SIZE and 0 <= y < SIZE) or board[x, y] != EMPTY:
                    raise RuntimeError(
                        f"Rapfi返回非法候选：{candidate.move}, history={history}"
                    )
                if candidate.move in moves:
                    raise RuntimeError("Rapfi返回重复候选")
                moves.add(candidate.move)
            self.cache[key] = result
            self.queries += 1
            if (
                self.args.progress_every
                and self.queries % self.args.progress_every == 0
            ):
                print(
                    f"Tree {self.root_id}: searches={self.queries}, unique_positions={len(self.boards)}",
                    flush=True,
                )
        return self.cache[key]

    def record(self, board, evaluation, mate_seen=0, source=SampleType.NORMAL):
        kind, value = encode_eval(evaluation)
        mate = kind != EvalKind.NORMAL
        if source == SampleType.NORMAL and mate and mate_seen >= self.args.mate_samples:
            return mate_seen + 1
        key = board_key(board, self.args.dedup_symmetry)
        previous = self.seen.get(key)
        if previous is None:
            self.seen[key] = len(self.boards)
            self.boards.append(board.copy())
            self.kinds.append(kind)
            self.values.append(value)
            self.types.append(source)
        elif source_priority(source) > source_priority(self.types[previous]):
            self.kinds[previous], self.values[previous], self.types[previous] = (
                kind,
                value,
                source,
            )
        return mate_seen + int(mate)

    @staticmethod
    def normal_choices(result: Analysis) -> list[Candidate]:
        return [c for c in result.candidates if isinstance(c.evaluation, int)]

    @staticmethod
    def play(history: tuple[Move, ...], board: np.ndarray, move: Move):
        child = board.copy()
        side = BLACK if len(history) % 2 == 0 else WHITE
        if not (0 <= move[0] < SIZE and 0 <= move[1] < SIZE) or child[move] != EMPTY:
            raise RuntimeError(f"Invalid move {move}")
        child[move] = side
        terminal = has_five(child, move, side) or len(history) + 1 == SIZE**2
        return (*history, move), child, terminal

    def extra_branch(self, history, board, move, source):
        # 对每个子局面重新搜索，标签始终是子局面当前行棋方的估值
        steps = self.args.tactical_plies if source == SampleType.TACTICAL else 1
        for _ in range(steps):
            history, board, terminal = self.play(history, board, move)
            if terminal or len(history) >= self.args.max_plies:
                return
            try:
                result = self.analyze(
                    history,
                    board,
                    strong=source == SampleType.TACTICAL,
                    label_only=True,
                )
            except UnlabeledPositionError:
                return
            self.record(board, result.evaluation, source=source)
            move = result.best_move
            if isinstance(result.evaluation, int):
                return

    def collect_extras(self, history, board, result):
        key = board_key(board, self.args.dedup_symmetry)
        if key in self.extras_seen:
            return
        self.extras_seen.add(key)
        tactical_probe = self.rng.random() < self.args.tactical_prob
        deviation_probe = self.rng.random() < self.args.deviation_prob
        if not (tactical_probe or deviation_probe):
            return
        local = nearby_moves(board)
        selected = set()
        if tactical_probe:
            side = BLACK if len(history) % 2 == 0 else WHITE
            opponent = WHITE if side == BLACK else BLACK
            wins = threat_moves(board)
            pressure = threat_moves(board, stones=3)
            if (
                wins[side]
                or wins[opponent]
                or pressure[side]
                or pressure[opponent]
                or isinstance(result.evaluation, str)
            ):
                try:
                    parent = self.analyze(history, board, strong=True, label_only=True)
                except UnlabeledPositionError:
                    parent = None
                if parent is not None:
                    self.record(board, parent.evaluation, source=SampleType.TACTICAL)
                    # 最佳应对、直接防点、做杀候选，以及忽略威胁的偏差走法
                    choices = [parent.best_move, *sorted(wins[opponent])]
                    forcing = sorted(pressure[side] | pressure[opponent])
                    self.rng.shuffle(forcing)
                    choices.extend(forcing[:1])
                    misses = [
                        m
                        for m in local
                        if m not in wins[side] | wins[opponent]
                        and m != parent.best_move
                    ]
                    if misses:
                        choices.append(self.rng.choice(misses))
                    # 先保障包含最佳点和一个漏防点，再补其他防点/做杀点
                    if misses:
                        choices = [parent.best_move, choices[-1], *choices[1:-1]]
                    for move in choices:
                        if move in selected:
                            continue
                        _, _, terminal = self.play(history, board, move)
                        if terminal:
                            continue
                        selected.add(move)
                        self.extra_branch(history, board, move, SampleType.TACTICAL)
                        if len(selected) >= self.args.tactical_branches:
                            break
        if deviation_probe:
            excluded = selected | {c.move for c in result.candidates}
            choices = [move for move in local if move not in excluded]
            self.rng.shuffle(choices)
            for move in choices[: self.args.deviation_branches]:
                self.extra_branch(history, board, move, SampleType.DEVIATION)

    def mate_tail(self, history, board, mate_seen):
        while mate_seen < self.args.mate_samples and len(history) < self.args.max_plies:
            try:
                result = self.analyze(history, board)
            except UnlabeledPositionError:
                return
            mate_seen = self.record(board, result.evaluation, mate_seen)
            self.collect_extras(history, board, result)
            if isinstance(result.evaluation, int):
                return
            history, board, terminal = self.play(history, board, result.best_move)
            if terminal:
                return

    def generate(self, opening: Sequence[Move], rollouts: int) -> tuple[dict, int]:
        opening = tuple(opening)
        initial = board_from_moves(opening)
        stack = [(opening, initial, 0)]
        expanded, frontier = set(), []
        while stack:
            history, board, mate_seen = stack.pop()
            key = board_key(board, self.args.dedup_symmetry)
            if key in expanded or len(history) >= self.args.max_plies:
                continue
            expanded.add(key)
            try:
                result = self.analyze(history, board)
            except UnlabeledPositionError:
                continue
            mate_seen = self.record(board, result.evaluation, mate_seen)
            self.collect_extras(history, board, result)
            normal = self.normal_choices(result)
            mates = [c for c in result.candidates if isinstance(c.evaluation, str)]
            if mates and mate_seen < self.args.mate_samples:
                h, b, terminal = self.play(history, board, self.rng.choice(mates).move)
                if not terminal:
                    self.mate_tail(h, b, mate_seen)
            if len(history) >= self.args.expand_plies:
                if normal:
                    frontier.append((history, board, mate_seen))
                continue
            for candidate in reversed(normal):
                h, b, terminal = self.play(history, board, candidate.move)
                if not terminal:
                    stack.append((h, b, mate_seen))
        completed, order = 0, []
        for _ in range(rollouts if frontier else 0):
            if not order:
                order = list(range(len(frontier)))
                self.rng.shuffle(order)
            history, board, mate_seen = frontier[order.pop()]
            first = True
            while len(history) < self.args.max_plies:
                try:
                    result = self.analyze(history, board)
                except UnlabeledPositionError:
                    break
                if not first:
                    mate_seen = self.record(board, result.evaluation, mate_seen)
                    self.collect_extras(history, board, result)
                first = False
                normal = self.normal_choices(result)
                if not normal:
                    if (
                        isinstance(result.evaluation, str)
                        and mate_seen < self.args.mate_samples
                    ):
                        h, b, terminal = self.play(history, board, result.best_move)
                        if not terminal:
                            self.mate_tail(h, b, mate_seen)
                    break
                history, board, terminal = self.play(
                    history, board, self.rng.choice(normal).move
                )
                if terminal:
                    break
            completed += 1
        root_key = hashlib.sha256(board_key(initial)).hexdigest().encode("ascii")
        arrays = {
            "boards": np.stack(self.boards)
            if self.boards
            else np.empty((0, SIZE, SIZE), dtype=np.uint8),
            "eval_kinds": np.asarray(self.kinds, dtype=np.uint8),
            "eval_values": np.asarray(self.values, dtype=np.int32),
            "root_ids": np.full(len(self.boards), self.root_id, dtype=np.int64),
            "root_keys": np.full(len(self.boards), root_key, dtype="S64"),
            "sample_types": np.asarray(self.types, dtype=np.uint8),
        }
        return arrays, completed


def seeded_rng(seed: int, purpose: str, index: int) -> Random:
    digest = hashlib.sha256(f"{seed}:{purpose}:{index}".encode()).digest()
    return Random(int.from_bytes(digest[:8], "little"))


@retry_engine_task
def sample_opening(args: Namespace, attempt: int):
    rng = seeded_rng(args.seed, "opening", attempt)
    history = (random_first_move(rng, args.first_radius),)
    board = board_from_moves(history)
    with RapfiEngine(args.engine, args.timeout, args.max_node) as engine:
        try:
            engine.restart()
            while len(history) < args.opening_plies:
                result = engine.analyze(history, args.candidates)
                normal = PositionSampler.normal_choices(result)
                if not normal or isinstance(result.evaluation, str):
                    return None
                history, board, terminal = PositionSampler.play(
                    history, board, rng.choice(normal).move
                )
                if terminal:
                    return None
            result = engine.analyze(history, 1)
            if not isinstance(result.evaluation, int):
                return None
            if args.opening_max_abs and abs(result.evaluation) > args.opening_max_abs:
                return None
        except UnlabeledPositionError:
            print(
                f"Opening attempt {attempt}: rejected because no evaluation was available",
                file=sys.stderr,
                flush=True,
            )
            return None
    return history


def validate_settings(saved, current, path):
    if saved != current:
        raise RuntimeError(f"Settings/version differ in {path}")


def validate_openings(openings, args, *, complete=False):
    histories, seen = [], set()
    for raw in openings:
        history = tuple(tuple(move) for move in raw)
        if len(history) != args.opening_plies:
            raise ValueError("Opening checkpoint has an incorrect ply count")
        board = board_from_moves(history)
        key = board_key(board)
        if key in seen:
            raise ValueError("Duplicate symmetric opening in checkpoint")
        seen.add(key)
        histories.append(history)
    if len(histories) > args.trees or (complete and len(histories) != args.trees):
        raise ValueError("Opening checkpoint has an incorrect tree count")
    return histories


def shard_settings(args: Namespace) -> dict:
    return {
        key: getattr(args, key)
        for key in (
            "seed",
            "trees",
            "timeout",
            "max_node",
            "first_radius",
            "opening_plies",
            "opening_max_abs",
            "opening_attempts",
            "rollouts",
            "candidates",
            "expand_plies",
            "max_plies",
            "mate_samples",
            "dedup_symmetry",
            "tactical_prob",
            "deviation_prob",
            "tactical_branches",
            "deviation_branches",
            "tactical_plies",
            "label_multiplier",
        )
    }


def save_npz(path: Path, arrays: dict):
    path.parent.mkdir(parents=True, exist_ok=True)
    tmp_path = path.with_name(path.name + ".tmp")
    with tmp_path.open("wb") as f:
        np.savez_compressed(f, **arrays)
    tmp_path.replace(path)


def save_json(path: Path, value):
    temporary = path.with_name(path.name + ".tmp")
    temporary.write_text(
        json.dumps(value, ensure_ascii=False, indent=2), encoding="utf-8"
    )
    temporary.replace(path)


def generate_openings(
    args: Namespace, checkpoint: Path | None = None
) -> list[tuple[Move, ...]]:
    openings, seen, next_attempt = [], set(), 0
    limit = args.opening_attempts or max(1000, args.trees * 100)
    settings = shard_settings(args) if checkpoint is not None else None
    if checkpoint is not None and checkpoint.exists():
        saved = json.loads(checkpoint.read_text(encoding="utf-8"))
        validate_settings(saved.get("settings"), settings, checkpoint)
        if "next_attempt" not in saved:
            raise RuntimeError(f"Missing next_attempt in {checkpoint}")
        openings = validate_openings(saved["openings"], args)
        seen = {board_key(board_from_moves(h)) for h in openings}
        next_attempt = saved["next_attempt"]
        if (
            not isinstance(next_attempt, int)
            or not len(openings) <= next_attempt <= limit
        ):
            raise ValueError("Invalid next_attempt in opening checkpoint")
        print(
            f"Resuming openings: {len(openings)}/{args.trees}; next attempt={next_attempt}",
            flush=True,
        )
        if len(openings) == args.trees:
            return openings
    if checkpoint is not None:
        checkpoint.parent.mkdir(parents=True, exist_ok=True)
    # 按attempt顺序提交，worker数、完成先后及失败重试不改变任务种子
    with ThreadPoolExecutor(max_workers=args.workers) as pool:
        for begin in range(next_attempt, limit, args.workers):
            attempts = range(begin, min(limit, begin + args.workers))
            for attempt, opening in zip(
                attempts, pool.map(lambda i: sample_opening(args, i), attempts)
            ):
                if opening is not None:
                    key = board_key(board_from_moves(opening))
                    if key not in seen:
                        seen.add(key)
                        openings.append(opening)
                        if len(openings) % 16 == 0 or len(openings) == args.trees:
                            print(
                                f"Unique {args.opening_plies}-ply openings: {len(openings)}/{args.trees}",
                                flush=True,
                            )
                if checkpoint is not None:
                    save_json(
                        checkpoint,
                        {
                            "settings": settings,
                            "openings": openings,
                            "next_attempt": attempt + 1,
                        },
                    )
                if len(openings) == args.trees:
                    return openings
    raise RuntimeError(
        f"Only {len(openings)} unique openings after {limit} attempts; "
        "increase --opening-attempts/--opening-plies/--opening-max-abs or --candidates"
    )


@retry_engine_task
def generate_tree(args: Namespace, tree_id: int, opening: Sequence[Move]):
    rng = seeded_rng(args.seed, "rollout", tree_id)
    with RapfiEngine(args.engine, args.timeout, args.max_node) as engine:
        engine.restart()
        sampler = PositionSampler(engine, args, rng, tree_id)
        arrays, completed = sampler.generate(opening, args.rollouts)
    counts = {
        source.name: int(np.count_nonzero(arrays["sample_types"] == source))
        for source in SampleType
    }
    normal = np.count_nonzero(arrays["eval_kinds"] == EvalKind.NORMAL)
    diagnostics_dir = getattr(args, "_diagnostics_dir", None)
    if diagnostics_dir is not None:
        path = Path(diagnostics_dir) / f"tree-{tree_id:06d}.unlabeled.json"
        if sampler.unlabeled or path.exists():
            save_json(
                path,
                {
                    "root_id": tree_id,
                    "unlabeled_queries": list(sampler.unlabeled.values()),
                },
            )
    print(
        f"Tree {tree_id}: rollouts={completed}/{args.rollouts}, searches={sampler.queries}, "
        f"NORMAL_EVAL={normal}, MATE={len(arrays['boards']) - normal}; sources={counts}; "
        f"unlabeled_queries={len(sampler.unlabeled)}",
        flush=True,
    )
    return arrays


def parse_args() -> Namespace:
    parser = ArgumentParser(
        description=__doc__.split("\n\n", 1)[0],
        formatter_class=ArgumentDefaultsHelpFormatter,
        epilog="使用相同采样配置重新运行可从检查点继续；--shard 仅保存分片。",
    )

    io = parser.add_argument_group("输入与输出")
    io.add_argument(
        "--engine",
        type=Path,
        default="./pbrain-rapfi-linux-clang-avx512vnni",
        help="Rapfi 教师引擎可执行文件路径",
    )
    io.add_argument(
        "--output",
        type=Path,
        default="dataset",
        help="输出 NPZ 文件路径，--shard 模式下为分片目录",
    )
    io.add_argument(
        "--shard",
        action="store_true",
        help="每棵采样树保存为独立文件，不合并为单个 NPZ",
    )

    opening = parser.add_argument_group("开局生成")
    opening.add_argument(
        "--trees", type=int, default=256, help="独立采样树（不同开局）的数量"
    )
    opening.add_argument(
        "--opening-plies", type=int, default=8, help="每个完整开局的落子手数"
    )
    opening.add_argument(
        "--opening-max-abs",
        type=int,
        default=1200,
        help="允许的开局普通评价绝对值上限；0 表示不限制",
    )
    opening.add_argument(
        "--opening-attempts",
        type=int,
        default=0,
        help="生成开局的最大尝试次数；0 表示 max(1000, trees * 100)",
    )
    opening.add_argument(
        "--first-radius",
        type=int,
        default=FIRST_RADIUS,
        help="首着距棋盘中心的采样半径",
    )

    sampling = parser.add_argument_group("普通采样")
    sampling.add_argument(
        "--rollouts", type=int, default=64, help="每棵采样树的随机续弈次数"
    )
    sampling.add_argument(
        "--candidates", type=int, default=4, help="MultiPV 搜索的候选走法数量上限"
    )
    sampling.add_argument(
        "--expand-plies",
        type=int,
        default=10,
        help="前期展开结束时的总落子手数（含开局），而非额外手数",
    )
    sampling.add_argument(
        "--max-plies", type=int, default=64, help="采样路径的总落子手数上限"
    )
    sampling.add_argument(
        "--mate-samples",
        type=int,
        default=2,
        help="每条普通采样路径的强制胜负样本数量上限",
    )

    branches = parser.add_argument_group("额外分支")
    branches.add_argument(
        "--tactical-prob",
        type=float,
        default=0.25,
        help="对每个新父局面尝试进行战术采样的概率",
    )
    branches.add_argument(
        "--deviation-prob",
        type=float,
        default=0.15,
        help="对每个新父局面尝试进行偏差采样的概率",
    )
    branches.add_argument(
        "--tactical-branches", type=int, default=3, help="每个父局面的战术分支数量上限"
    )
    branches.add_argument(
        "--deviation-branches", type=int, default=2, help="每个父局面的偏差分支数量上限"
    )
    branches.add_argument(
        "--tactical-plies", type=int, default=2, help="每条额外战术分支的最大续弈手数"
    )
    branches.add_argument(
        "--label-multiplier",
        type=int,
        default=3,
        help="战术标签搜索预算相对于普通搜索的倍率",
    )

    search = parser.add_argument_group("教师引擎搜索限制")
    search.add_argument(
        "--max-node",
        type=int,
        default=MAX_NODE,
        help="普通搜索的节点数预算；0 表示不限制",
    )
    search.add_argument(
        "--timeout",
        type=int,
        default=0,
        help="普通搜索的时间预算（毫秒）；0 表示不限制",
    )
    search.add_argument(
        "--engine-retries",
        type=int,
        default=2,
        help="引擎发生可恢复故障后以原随机种子重试整个开局或采样树的次数；0 表示不重试",
    )

    runtime = parser.add_argument_group("运行配置")
    runtime.add_argument("--workers", type=int, default=24, help="并行采样 worker 数量")
    runtime.add_argument("--seed", type=int, default=42, help="随机种子")
    runtime.add_argument(
        "--dedup-symmetry",
        action=BooleanOptionalAction,
        default=True,
        help="将旋转和镜像等价的局面视为相同局面",
    )
    runtime.add_argument(
        "--progress-every",
        type=int,
        default=256,
        help="每棵采样树的搜索进度打印间隔（搜索次数）；0 表示关闭",
    )

    args = parser.parse_args()
    if (
        min(
            args.trees,
            args.rollouts,
            args.workers,
            args.tactical_branches,
            args.deviation_branches,
            args.tactical_plies,
            args.label_multiplier,
        )
        < 1
    ):
        parser.error(
            "counts, workers, branch lengths and label-multiplier must be positive"
        )
    if not 0 <= args.first_radius <= SIZE // 2 or not 1 <= args.candidates <= 32:
        parser.error("Require 0 <= first-radius <= 7 and 1 <= candidates <= 32")
    if not 1 <= args.opening_plies <= args.expand_plies < args.max_plies <= SIZE**2:
        parser.error("Require 1 <= opening-plies <= expand-plies < max-plies <= 225")
    if not 0 <= args.tactical_prob <= 1 or not 0 <= args.deviation_prob <= 1:
        parser.error("tactical-prob and deviation-prob must be in [0,1]")
    if min(
        args.mate_samples,
        args.max_node,
        args.timeout,
        args.progress_every,
        args.opening_attempts,
        args.opening_max_abs,
        args.engine_retries,
    ) < 0 or not (args.max_node or args.timeout):
        parser.error("limits must be nonnegative, with a positive node or time limit")
    args.engine = Path(which(args.engine) or args.engine).expanduser().resolve()
    if not args.engine.is_file():
        parser.error(f"Rapfi executable not found: {args.engine}")
    return args


def main():
    args = parse_args()
    output = (
        args.output if args.output.suffix == ".npz" else args.output.with_suffix(".npz")
    )
    workdir = args.output if args.shard else output.with_suffix(".parts")
    opening_checkpoint = (
        workdir / "openings.json"
        if args.shard
        else output.with_suffix(".openings.json")
    )
    workdir.mkdir(parents=True, exist_ok=True)
    settings, manifest = shard_settings(args), workdir / "setting.json"
    finished = set()
    args._diagnostics_dir = workdir
    if manifest.exists():
        saved = json.loads(manifest.read_text(encoding="utf-8"))
        validate_settings(saved.get("settings"), settings, manifest)
        openings = validate_openings(saved["openings"], args, complete=True)
    else:
        if any(workdir.glob("*.npz")):
            raise RuntimeError(
                f"NPZ checkpoints exist without a manifest in {workdir}; use a new --output"
            )
        openings = generate_openings(args, opening_checkpoint)
        save_json(manifest, {"settings": settings, "openings": openings})
    for path in workdir.glob("*.npz"):
        match = re.fullmatch(r"tree-(\d+)\.npz", path.name)
        if not match or int(match[1]) >= args.trees:
            raise RuntimeError(f"Unexpected tree file: {path}")
        root_id = int(match[1])
        expected_key = (
            hashlib.sha256(board_key(board_from_moves(openings[root_id])))
            .hexdigest()
            .encode("ascii")
        )
        with np.load(path, allow_pickle=False) as saved:
            if not np.all(saved["root_ids"] == root_id) or not np.all(
                saved["root_keys"] == expected_key
            ):
                raise RuntimeError(
                    f"Tree checkpoint has wrong opening identity: {path}"
                )
        finished.add(root_id)
    jobs = [i for i in range(args.trees) if i not in finished]
    print(f"Tree checkpoints: {len(finished)}/{args.trees} complete", flush=True)

    def run(tree_id):
        arrays = generate_tree(args, tree_id, openings[tree_id])
        save_npz(workdir / f"tree-{tree_id:06d}.npz", arrays)
        return tree_id

    if jobs:
        with ThreadPoolExecutor(max_workers=args.workers) as pool:
            for _ in pool.map(run, jobs):
                pass
    else:
        print("All requested trees are already saved.", flush=True)
    if args.shard:
        return
    chunks = []
    for root_id in range(args.trees):
        with np.load(workdir / f"tree-{root_id:06d}.npz", allow_pickle=False) as saved:
            chunks.append({key: saved[key] for key in empty_arrays()})
    arrays = merge_samples(chunks, args.dedup_symmetry)
    save_npz(output, arrays)
    counts = {
        s.name: int(np.count_nonzero(arrays["sample_types"] == s)) for s in SampleType
    }
    print(
        f"Saved {output}: {len(arrays['boards'])} unique labeled positions; sources={counts}",
        flush=True,
    )
    print(
        f"Completed tree checkpoints are retained in {workdir}; rerun the same command to resume.",
        flush=True,
    )


if __name__ == "__main__":
    main()
