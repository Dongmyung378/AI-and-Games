"""Portable source builds and bounded persistent V2 engine processes."""
from __future__ import annotations

import hashlib
import json
import os
from pathlib import Path
import platform
import queue
import shlex
import shutil
import signal
import subprocess
import threading
import time

ROOT = Path(__file__).resolve().parents[1]


def sha256(path: Path) -> str:
    digest = hashlib.sha256()
    with Path(path).open("rb") as handle:
        for block in iter(lambda: handle.read(1024 * 1024), b""):
            digest.update(block)
    return digest.hexdigest()


def executable_default() -> Path:
    return ROOT / ".local" / "bin" / ("hex_search.exe" if os.name == "nt" else "hex_search")


def environment() -> dict:
    """Report hardware context without claiming the reported CPU count is quota."""
    data = {"system": platform.system(), "release": platform.release(),
            "machine": platform.machine(), "python": platform.python_version(),
            "cpu_model": platform.processor(), "logical_cpus": os.cpu_count()}
    if hasattr(os, "sched_getaffinity"):
        data["affinity_cpus"] = len(os.sched_getaffinity(0))
    for name in ("cpu.max", "memory.max"):
        path = Path("/sys/fs/cgroup") / name
        if path.is_file():
            data["cgroup_" + name.replace(".", "_")] = path.read_text().strip()
    cpuinfo = Path("/proc/cpuinfo")
    if cpuinfo.is_file():
        for line in cpuinfo.read_text(errors="replace").splitlines():
            if line.startswith("model name"):
                data["cpu_model"] = line.partition(":")[2].strip()
                break
    return data


def hardware_signature(data: dict | None = None) -> dict:
    """Coarse public grouping plus a hashed host identity; never expose a hostname."""
    data = data or environment()
    keys = ("system", "release", "machine", "cpu_model", "logical_cpus", "affinity_cpus",
            "cgroup_cpu_max", "cgroup_memory_max")
    hardware = {key: data[key] for key in keys if key in data}
    digest = hashlib.sha256(json.dumps(hardware, sort_keys=True).encode()).hexdigest()
    return {"hardware_sha256": digest,
            "host_sha256": hashlib.sha256(platform.node().encode()).hexdigest(),
            "hardware": hardware,
            "scope": "Allocation fingerprint, not a benchmark score or independent external review."}


def resolve_compiler(compiler: str | None = None) -> list[str]:
    if compiler:
        direct = Path(compiler)
        command = [str(direct)] if direct.is_file() else shlex.split(compiler, posix=os.name != "nt")
        if len(command) == 1 and Path(command[0]).stem.lower() == "zig":
            command.append("c++")
        resolved = shutil.which(command[0]) or (str(Path(command[0]).resolve()) if Path(command[0]).is_file() else None)
        if not resolved:
            raise ValueError("Compiler does not exist: " + command[0])
        command[0] = resolved
        return command
    for name in ("g++", "clang++", "zig"):
        path = shutil.which(name)
        if path:
            return [path, "c++"] if name == "zig" else [path]
    raise ValueError("Install a C++17 compiler (g++, clang++ or zig c++) and retry.")


def _pgo_training_positions() -> list[tuple[str, str, int, str, str]]:
    """Fixed 11x11 opening/midgame/late positions for PGO branch profiling."""
    def make_pos(moves: list[tuple[int, int, str]]) -> str:
        grid = [["0"] * 11 for _ in range(11)]
        for r, c, col in moves:
            grid[r][c] = col
        return ",".join("".join(row) for row in grid)

    return [
        ("opening_4", "R", 5, "5,6", make_pos([(5, 5, "R"), (4, 5, "B"), (6, 4, "R"), (5, 6, "B")])),
        ("midgame_20", "R", 21, "4,5", make_pos([
            (4, 5, "B"), (5, 6, "B"), (6, 5, "R"), (6, 6, "R"), (7, 1, "R"), (7, 3, "B"), (7, 5, "B"), (7, 6, "R"),
            (8, 1, "R"), (8, 2, "R"), (8, 3, "R"), (8, 4, "R"), (8, 5, "B"), (8, 6, "R"), (9, 1, "B"), (9, 2, "B"),
            (9, 3, "B"), (9, 4, "B"), (9, 5, "R"), (9, 6, "B"),
        ])),
        ("late_40", "R", 41, "3,1", make_pos([
            (2, 5, "R"), (2, 6, "B"), (3, 1, "B"), (3, 5, "R"), (3, 6, "B"), (4, 0, "R"), (4, 1, "B"), (4, 5, "R"),
            (4, 6, "B"), (5, 0, "R"), (5, 1, "B"), (5, 4, "R"), (5, 5, "B"), (6, 0, "R"), (6, 1, "B"), (6, 4, "R"),
            (7, 0, "R"), (7, 1, "B"), (7, 3, "R"), (7, 4, "B"), (8, 0, "R"), (8, 1, "B"), (8, 2, "R"), (8, 3, "B"),
            (9, 0, "R"), (9, 1, "B"), (9, 2, "R"), (9, 3, "R"), (9, 4, "R"), (9, 5, "R"), (9, 6, "R"), (9, 7, "R"),
            (10, 0, "R"), (10, 1, "B"), (10, 2, "B"), (10, 3, "B"), (10, 4, "B"), (10, 5, "B"), (10, 6, "B"), (10, 7, "B"),
        ])),
    ]


def _run_pgo_workload(executable: Path) -> None:
    positions = _pgo_training_positions()
    lines = "\n".join(f"V2;{col};11;CHANGE;{last};{bstr};{turn}" for _, col, turn, last, bstr in positions) + "\n"
    for workers, secs in ((1, 0.25), (4, 0.35)):
        cmd = [
            str(executable), "--policy", "grave_ucb", "--seed", "378", "--workers", str(workers),
            "--seconds", str(secs), "--node-cap", "500000", "--memory-mb", "256",
            "--shared-tree", "1", "--solver", "1", "--two-dist", "1",
            "--pat-prior", "1", "--tactics", "0", "--swap", "0",
            "--tree-reuse", "0",
        ]
        run = subprocess.run(cmd, input=lines, capture_output=True, text=True, timeout=60)
        if run.returncode:
            raise RuntimeError("PGO training workload failed:\n" + run.stderr[-4000:])


def build(source: Path | None = None, output: Path | None = None,
          compiler: str | None = None, opt: str = "portable") -> dict:
    if opt not in ("portable", "native", "pgo"):
        raise ValueError("opt must be one of: portable, native, pgo.")
    source = Path(source or ROOT / "native/hex_search.cpp").resolve()
    output = Path(output or executable_default()).resolve()
    if not source.is_file():
        raise ValueError("Source file not found: " + str(source))
    if output == source:
        raise ValueError("Build output must not overwrite the source file.")
    output.parent.mkdir(parents=True, exist_ok=True)
    command = resolve_compiler(compiler)
    version = subprocess.run(command + ["--version"], capture_output=True, text=True, timeout=20, check=True).stdout.strip()
    is_clang = "clang" in (str(command[0]) + version).lower()
    base_flags = ["-std=c++17", "-O3", "-pthread"]
    if os.name == "nt" and "mingw" in (str(command[0]) + version).lower():
        base_flags += ["-static", "-static-libgcc", "-static-libstdc++"]

    if opt == "portable":
        full_command = command + base_flags + [str(source), "-o", str(output)]
        completed = subprocess.run(full_command, capture_output=True, text=True, timeout=180)
        if completed.returncode:
            raise RuntimeError("Native build failed:\n" + completed.stderr[-12000:])
    elif opt == "native":
        full_command = command + base_flags + ["-march=native", "-flto", str(source), "-o", str(output)]
        completed = subprocess.run(full_command, capture_output=True, text=True, timeout=180)
        if completed.returncode:
            raise RuntimeError("Native build failed:\n" + completed.stderr[-12000:])
    else:
        pgo_dir = output.parent / f".pgo_{os.getpid()}_{int(time.time() * 1000)}"
        gen_exe = pgo_dir / (output.stem + "_gen" + output.suffix)
        pgo_dir.mkdir(parents=True, exist_ok=True)
        try:
            if is_clang:
                raw_prof = pgo_dir / "default.profraw"
                merged_prof = pgo_dir / "merged.profdata"
                gen_cmd = command + base_flags + ["-march=native", f"-fprofile-instr-generate={raw_prof}", str(source), "-o", str(gen_exe)]
                stage1 = subprocess.run(gen_cmd, capture_output=True, text=True, timeout=180)
                if stage1.returncode:
                    raise RuntimeError("PGO stage-1 build failed:\n" + stage1.stderr[-12000:])
                _run_pgo_workload(gen_exe)
                profdata = shutil.which("llvm-profdata")
                if not profdata:
                    raise RuntimeError("llvm-profdata is required for clang PGO builds.")
                merge = subprocess.run([profdata, "merge", "-output", str(merged_prof), str(raw_prof)], capture_output=True, text=True, timeout=60)
                if merge.returncode:
                    raise RuntimeError("llvm-profdata merge failed:\n" + merge.stderr[-4000:])
                full_command = command + base_flags + ["-march=native", "-flto", f"-fprofile-instr-use={merged_prof}", str(source), "-o", str(output)]
            else:
                gen_cmd = command + base_flags + ["-march=native", f"-fprofile-generate={pgo_dir}", str(source), "-o", str(gen_exe)]
                stage1 = subprocess.run(gen_cmd, capture_output=True, text=True, timeout=180)
                if stage1.returncode:
                    raise RuntimeError("PGO stage-1 build failed:\n" + stage1.stderr[-12000:])
                _run_pgo_workload(gen_exe)
                full_command = command + base_flags + ["-march=native", "-flto", f"-fprofile-use={pgo_dir}", "-fprofile-correction", str(source), "-o", str(output)]
            stage2 = subprocess.run(full_command, capture_output=True, text=True, timeout=180)
            if stage2.returncode:
                raise RuntimeError("PGO stage-2 build failed:\n" + stage2.stderr[-12000:])
        finally:
            shutil.rmtree(pgo_dir, ignore_errors=True)

    receipt = {"schema_version": 1, "kind": "native", "opt": opt,
               "source": str(source), "source_sha256": sha256(source),
               "compiler": command, "compiler_version": version,
               "compiler_sha256": sha256(Path(command[0])), "command": full_command,
               "executable": str(output), "executable_sha256": sha256(output),
               "environment": environment()}
    output.with_name(output.name + ".build.json").write_text(json.dumps(receipt, indent=2) + "\n", encoding="utf-8")
    test = subprocess.run([str(output), "--self-test"], capture_output=True, text=True, timeout=30)
    receipt["self_test"] = {"returncode": test.returncode, "stdout": test.stdout.strip(), "stderr": test.stderr.strip()}
    if test.returncode:
        raise RuntimeError("Native self-test failed: " + test.stderr + test.stdout)
    output.with_name(output.name + ".build.json").write_text(json.dumps(receipt, indent=2) + "\n", encoding="utf-8")
    return receipt


if os.name == "nt":
    import ctypes as _ctypes
    from ctypes import wintypes as _wintypes

    class _WinProcessMemoryCounters(_ctypes.Structure):
        _fields_ = [("cb", _wintypes.DWORD), ("PageFaultCount", _wintypes.DWORD)] + [
            (name, _ctypes.c_size_t) for name in (
                "PeakWorkingSetSize", "WorkingSetSize", "QuotaPeakPagedPoolUsage", "QuotaPagedPoolUsage",
                "QuotaPeakNonPagedPoolUsage", "QuotaNonPagedPoolUsage", "PagefileUsage", "PeakPagefileUsage",
            )
        ]

    _GET_PROC_MEM = _ctypes.windll.psapi.GetProcessMemoryInfo
    _GET_PROC_MEM.argtypes = [_wintypes.HANDLE, _ctypes.POINTER(_WinProcessMemoryCounters), _wintypes.DWORD]
    _GET_PROC_MEM.restype = _wintypes.BOOL


class EngineError(RuntimeError):
    def __init__(self, status: str, message: str, response_seconds: float | None = None):
        super().__init__(message)
        self.status = status
        self.response_seconds = response_seconds


class NativeProcess:
    """One process per participant and game. Reader threads prevent pipe deadlock."""
    def __init__(self, command: list[str]):
        self.command = command
        self.telemetry: list[dict] = []
        self.lines: queue.Queue = queue.Queue()
        self._lock = threading.Lock()
        self.peak_rss_bytes = None
        self._stop_sampling = threading.Event()
        options = {"start_new_session": True} if os.name != "nt" else {"creationflags": subprocess.CREATE_NO_WINDOW}
        self.process = subprocess.Popen(command, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                        stderr=subprocess.PIPE, text=True, encoding="utf-8",
                                        errors="replace", bufsize=1, **options)
        self._threads = [threading.Thread(target=self._read_stdout, daemon=True),
                         threading.Thread(target=self._read_stderr, daemon=True),
                         threading.Thread(target=self._sample_memory, daemon=True)]
        for thread in self._threads:
            thread.start()

    def _read_stdout(self):
        try:
            for line in self.process.stdout:
                self.lines.put(line.rstrip("\r\n"))
        finally:
            self.lines.put(None)

    def _read_stderr(self):
        for line in self.process.stderr:
            line = line.strip()
            try:
                item = json.loads(line)
            except json.JSONDecodeError:
                item = {"kind": "stderr_text", "text": line[:4000]}
            with self._lock:
                self.telemetry.append(item)

    def _memory_bytes(self):
        if os.name == "nt":
            counters = _WinProcessMemoryCounters()
            counters.cb = _ctypes.sizeof(counters)
            if _GET_PROC_MEM(int(self.process._handle), _ctypes.byref(counters), counters.cb):
                return counters.PeakWorkingSetSize
            return None
        try:
            for line in Path(f"/proc/{self.process.pid}/status").read_text().splitlines():
                if line.startswith("VmHWM:"):
                    return int(line.split()[1]) * 1024
        except (OSError, ValueError):
            return None

    def _sample_memory(self):
        while not self._stop_sampling.is_set():
            try:
                value = self._memory_bytes()
                if value is not None:
                    self.peak_rss_bytes = max(value, self.peak_rss_bytes or 0)
            except (OSError, AttributeError):
                pass
            self._stop_sampling.wait(.05)

    def request(self, message: str, timeout: float) -> tuple[tuple[int, int], float]:
        started = time.perf_counter()
        if timeout <= 0:
            raise EngineError("timeout", "Participant exhausted its game budget.")
        try:
            self.process.stdin.write(message + "\n")
            self.process.stdin.flush()
        except (OSError, BrokenPipeError):
            raise EngineError("process_error", "Native process exited before receiving a position.") from None
        try:
            line = self.lines.get(timeout=timeout)
        except queue.Empty:
            raise EngineError("timeout", "Native response exceeded the configured timeout.", time.perf_counter() - started) from None
        if line is None:
            raise EngineError("process_error", "Native stdout closed without a move.")
        fields = line.split(",")
        try:
            if len(fields) != 2:
                raise ValueError
            move = int(fields[0]), int(fields[1])
        except ValueError:
            raise EngineError("protocol_error", "Expected exactly two comma-separated integer coordinates.") from None
        return move, time.perf_counter() - started

    def close(self):
        value = self._memory_bytes()
        if value is not None:
            self.peak_rss_bytes = max(value, self.peak_rss_bytes or 0)
        self._stop_sampling.set()
        try:
            if self.process.stdin and not self.process.stdin.closed:
                self.process.stdin.close()
            self.process.wait(timeout=0.5)
        except (OSError, subprocess.TimeoutExpired):
            if self.process.poll() is None:
                if os.name != "nt":
                    try:
                        os.killpg(self.process.pid, signal.SIGKILL)
                    except ProcessLookupError:
                        pass
                else:
                    self.process.kill()
                self.process.wait(timeout=3)
        for thread in self._threads:
            thread.join(timeout=1)
        for stream in (self.process.stdout, self.process.stderr):
            if stream:
                stream.close()

    def __enter__(self):
        return self

    def __exit__(self, *args):
        self.close()
