"""五子棋项目的构建与打包脚本。

all 子命令负责协调完整构建流程，按需准备 Rapfi 教师引擎，
并复用已存在的数据集与模型。各独立子命令也可以单独执行。
所有构建步骤均以本脚本所在目录为项目根目录。
"""

import hashlib
import platform
import shlex
import shutil
import subprocess
import sys
from argparse import SUPPRESS, ArgumentParser
from collections.abc import Callable
from dataclasses import dataclass
from pathlib import Path
from tempfile import TemporaryDirectory
from urllib.request import urlopen

ROOT = Path(__file__).resolve().parent
UI_DIR = ROOT / "ui"
DATASET = ROOT / "dataset.npz"
MODEL_PT = ROOT / "model.pt"
MODEL_LCL = ROOT / "model.lcl"
DIST_DIR = ROOT / "dist"
RAPFI_DIR = ROOT / "rapfi"
RAPFI_URL = "https://github.com/dotb1ue/rapfi/releases/download/250615/Rapfi-engine.7z"
RAPFI_SHA256 = "1a3e24024062a153ac079060ee9589a37c6bdd1ecc54fed3908793c519594e05"

IS_WINDOWS = sys.platform == "win32"


def run(args, *command, cwd=ROOT):
    cmd = list(map(str, command))
    display = subprocess.list2cmdline(cmd) if IS_WINDOWS else shlex.join(cmd)
    print(f"[{cwd.name}] {display}", flush=True)
    if args.dry_run:
        return
    cmd[0] = shutil.which(cmd[0]) or cmd[0]  # 也能找到Windows上的pnpm.cmd
    subprocess.run(cmd, cwd=cwd, check=True)


class Argument:
    args: tuple
    kwargs: dict[str, object]

    def __init__(self, *args, **kwargs):
        self.args = args
        self.kwargs = kwargs


@dataclass(frozen=True)
class Command:
    name: str
    func: Callable
    arguments: list[Argument]
    forward: bool = False  # 标记了forward的子命令可以在args.extra中收到--后的转发参数


def download(args):
    """下载、校验并解压 Rapfi 教师引擎；目录已存在时跳过。"""
    print("[DOWNLOAD]")
    if RAPFI_DIR.is_dir():
        print(f"引擎已存在，跳过下载：{RAPFI_DIR}")
        return
    print(f"校验并解压{args.archive or RAPFI_URL}到{RAPFI_DIR}", flush=True)
    if args.dry_run:
        return
    with TemporaryDirectory(dir=ROOT) as tmp:
        archive = args.archive
        # 未提供rapfi程序压缩包的时候直接下载
        if archive is None:
            archive = Path(tmp) / "Rapfi-engine.7z"
            with urlopen(RAPFI_URL) as src, archive.open("wb") as dst:
                shutil.copyfileobj(src, dst)
        with archive.open("rb") as src:
            digest = hashlib.file_digest(src, "sha256")
        if digest.hexdigest() != RAPFI_SHA256:
            raise ValueError(f"Rapfi的SHA-256不匹配，实际值为{digest.hexdigest()}")
        dir = Path(tmp) / "engine"
        dir.mkdir()
        run(
            args, "cmake", "-E", "tar", "xf", archive.resolve(), cwd=dir
        )  # 使用cmake跨平台解压7z，因为python标准库没有
        if not IS_WINDOWS:
            for path in dir.glob("pbrain-rapfi-linux*"):
                if path.is_file() and not path.is_symlink():
                    path.chmod(path.stat().st_mode | 0o100)  # 为linux文件加上可执行权限
        dir.rename(RAPFI_DIR)


DOWNLOAD_COMMAND = Command(
    "download",
    download,
    [
        Argument(
            "--archive",
            type=Path,
            help="使用本地 Rapfi-engine.7z；未指定时从 GitHub 下载",
        )
    ],
)


def cpu_variants() -> list[str]:
    """按优先级列出Rapfi 250615中最适合当前宿主机的版本"""
    machine = platform.machine().lower()
    if sys.platform == "darwin" and machine in ("arm64", "aarch64"):  # 处理macOS
        return ["apple-silicon"]
    elif machine not in ("x86_64", "amd64"):
        return []
    elif sys.platform == "win32":  # 处理Windows
        from ctypes import windll

        has = windll.kernel32.IsProcessorFeaturePresent
        if not has(38):  # PF_SSE4_2_INSTRUCTIONS_AVAILABLE
            return []
        elif not has(40):  # PF_AVX2_INSTRUCTIONS_AVAILABLE
            return ["sse"]
        else:
            return ["avx2", "sse"]
    elif sys.platform != "linux":
        return []
    # 处理Linux
    try:
        lines = Path("/proc/cpuinfo").read_text().splitlines()
    except OSError:
        return []
    # 取所有逻辑处理器的共同指令集
    cores = [
        set(line.partition(":")[2].split())
        for line in lines
        if line.startswith("flags")
    ]  # 分别取出所有处理器的指令集
    if not cores:
        return []
    flags = set.intersection(*cores)  # 取所有处理器指令集的交集
    sse = {"pni", "ssse3", "sse4_1", "sse4_2", "popcnt"}  # linux把SSE3标记为pni
    avx2 = sse | {"avx", "avx2", "fma"}
    avx512 = avx2 | {"f16c", "bmi2", "avx512f", "avx512dq", "avx512bw"}
    requirements = {
        "avx512vnni": avx512 | {"avx512vl", "avx512_vnni"},
        "avx512": avx512,
        "avxvnni": avx2 | {"avx_vnni"},
        "avx2": avx2,
        "sse": sse,
    }
    return [name for name, required in requirements.items() if required <= flags]


def find_engine() -> Path | None:
    templates = {
        "linux": "pbrain-rapfi-linux-clang-{}",
        "win32": "pbrain-rapfi-windows-{}.exe",
        "darwin": "pbrain-rapfi-macos-{}",
    }
    for variant in cpu_variants():
        path = RAPFI_DIR / templates[sys.platform].format(variant)
        if path.is_file():
            return path
    return None


def dataset(args, *defaults):
    """使用 Rapfi 生成训练数据集。"""
    print("[DATASET]")
    engine = args.engine or find_engine()
    engine_option = ["--engine", engine] if engine else []
    # 两个Python子脚本的普通单值选项均以后出现的值为准
    run(args, sys.executable, "dataset.py", *engine_option, *defaults, *args.extra)


DATASET_COMMAND = Command(
    "dataset",
    dataset,
    [
        Argument(
            "--engine",
            type=Path,
            help=(
                "手动指定 Rapfi 可执行文件（all 跳过自动下载）；"
                "未指定时尝试从 rapfi/ 自动选择"
            ),
        )
    ],
    True,
)


def train(args, *defaults):
    """训练并导出局面评估模型。"""
    run(
        args,
        sys.executable,
        "train.py",
        "--dataset",
        DATASET.name,
        *defaults,
        *args.extra,
    )


TRAIN_COMMAND = Command("train", train, [], True)


def server(args):
    """编译并安装 C++ 服务端。"""
    print("[SERVER]")
    run(args, "cmake", f"-DTARGET={args.target}", "-P", "build_server.cmake")


SERVER_COMMAND = Command(
    "server",
    server,
    [
        Argument(
            "--target",
            choices=["native", "cross", "both", "auto"],
            default="auto",
            help=(
                "native：原生编译；cross：Linux 到 Windows x86-64 交叉编译；"
                "both：两者均构建；auto：检测到可用的交叉编译器时构建两者，"
                "否则仅原生编译（默认：auto）"
            ),
        )
    ],
)


def ui(args):
    """按需安装前端依赖并构建 Web UI。"""
    print("[UI]")
    if not (UI_DIR / "node_modules").is_dir():
        run(args, "pnpm", "install", "--frozen-lockfile", cwd=UI_DIR)
    run(args, "pnpm", "build", *args.extra, cwd=UI_DIR)


UI_COMMAND = Command("ui", ui, [], True)


def require_file(path):
    if not path.is_file():
        raise FileNotFoundError(f"文件缺失：{path}")


def package(args):
    """汇总已有产物至 dist/ 并生成 gomoku.zip。"""
    print("[PACKAGE]")
    if args.dry_run:
        return
    files = [MODEL_PT, MODEL_LCL]
    if not args.no_dataset:
        files.append(DATASET)
    for path in files:
        require_file(path)
    if not any((DIST_DIR / name).is_file() for name in ("gomoku", "gomoku.exe")):
        raise FileNotFoundError("dist中没有服务端，请先运行server")
    require_file(UI_DIR / "dist/index.html")
    for path in files:
        shutil.copy2(path, DIST_DIR / path.name)
    if args.no_dataset:
        (DIST_DIR / DATASET.name).unlink(missing_ok=True)
    web = DIST_DIR / "ui" / "dist"
    if web.exists():
        shutil.rmtree(web)
    shutil.copytree(UI_DIR / "dist", web)
    shutil.make_archive(str(ROOT / "gomoku"), "zip", DIST_DIR)


PACKAGE_COMMAND = Command(
    "package",
    package,
    [
        Argument(
            "--no-dataset",
            action="store_true",
            help="发布包不包含数据集；若需要训练模型，all 仍会按需生成数据集",
        )
    ],
)


def build_all(args):
    """执行完整构建流程，复用已有数据集与模型，按需准备 Rapfi。"""
    print("[ALL]")
    server(args)
    needs_training = not MODEL_PT.is_file() or not MODEL_LCL.is_file()
    if not DATASET.is_file() and (needs_training or not args.no_dataset):
        if args.engine is None:
            download(args)
        dataset(args)
    if needs_training:
        train(args)
    ui(args)
    package(args)


ALL_COMMAND = Command(
    "all",
    build_all,
    DOWNLOAD_COMMAND.arguments
    + DATASET_COMMAND.arguments
    + SERVER_COMMAND.arguments
    + PACKAGE_COMMAND.arguments,
)


COMMANDS = [
    DOWNLOAD_COMMAND,
    DATASET_COMMAND,
    TRAIN_COMMAND,
    SERVER_COMMAND,
    UI_COMMAND,
    PACKAGE_COMMAND,
    ALL_COMMAND,
]


def main():
    parser = ArgumentParser(description=__doc__, allow_abbrev=False)
    dry_run_help = "显示构建步骤和外部命令，不执行实际操作"
    parser.add_argument("--dry-run", action="store_true", help=dry_run_help)
    subparsers = parser.add_subparsers(required=True, title="子命令")
    for command in COMMANDS:
        epilog = None
        if command.forward:
            if command.name == "ui":
                epilog = "可使用 -- 将后续参数转发给 pnpm build。"
            else:
                epilog = (
                    f"可使用 -- 将后续参数转发给 {command.name}.py，"
                    f"例如：python build.py {command.name} -- --help"
                )
        sub = subparsers.add_parser(
            command.name,
            help=command.func.__doc__,
            description=command.func.__doc__,
            epilog=epilog,
            allow_abbrev=False,
        )
        sub.add_argument(
            "--dry-run", action="store_true", default=SUPPRESS, help=dry_run_help
        )
        for argument in command.arguments:
            sub.add_argument(*argument.args, **argument.kwargs)
        sub.set_defaults(func=command.func, forward=command.forward)
    argv = sys.argv[1:]
    split = argv.index("--") if "--" in argv else len(argv)
    args = parser.parse_args(argv[:split])
    args.extra = argv[split + 1 :]
    if args.extra and not args.forward:
        parser.error("该命令不支持使用--转发后面的参数")
    args.func(args)


if __name__ == "__main__":
    main()
