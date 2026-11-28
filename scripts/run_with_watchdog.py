"""Run commands or sequential step pipelines with a strict per-step inactivity watchdog.

If a step emits no new log bytes on stdout/stderr for `--inactivity-timeout` seconds
(default: 120s), its entire process tree is killed immediately with exit code 124.
Active steps that keep emitting logs reset the inactivity timer on every log chunk.
"""
from __future__ import annotations

import argparse
from collections import deque
from dataclasses import asdict, dataclass
import json
import os
from pathlib import Path
import queue
import shlex
import signal
import subprocess
import sys
import threading
import time
from typing import Sequence

sys.path.insert(0, str(Path(__file__).resolve().parent))
import msvc_env


EXIT_INACTIVITY_TIMEOUT = 124
EXIT_TOTAL_TIMEOUT = 125
EXIT_LAUNCH_ERROR = 127


@dataclass
class StepResult:
    name: str
    command: list[str]
    cwd: str
    status: str
    exit_code: int
    elapsed_seconds: float
    idle_seconds_at_exit: float
    inactivity_timeout_seconds: float
    log_file: str | None = None


def kill_process_tree(proc: subprocess.Popen[bytes]) -> None:
    """Terminate proc and every descendant process immediately."""
    if proc.poll() is not None:
        return
    if os.name == "nt":
        try:
            subprocess.run(
                ["taskkill", "/F", "/T", "/PID", str(proc.pid)],
                stdout=subprocess.DEVNULL,
                stderr=subprocess.DEVNULL,
                check=False,
                timeout=10,
            )
        except Exception:
            pass
    else:
        try:
            os.killpg(os.getpgid(proc.pid), signal.SIGKILL)
        except Exception:
            pass
    if proc.poll() is None:
        try:
            proc.kill()
        except Exception:
            pass
    try:
        proc.wait(timeout=3)
    except Exception:
        pass


def _reader_worker(fd: int, out_queue: queue.Queue[bytes | None]) -> None:
    try:
        while True:
            chunk = os.read(fd, 4096)
            if not chunk:
                break
            out_queue.put(chunk)
    except OSError:
        pass
    finally:
        out_queue.put(None)


def _should_inject_msvc_env(cmd_list: Sequence[str], force_msvc_env: bool) -> bool:
    if os.name != "nt":
        return False
    if force_msvc_env:
        return True
    if not cmd_list:
        return False
    head = Path(cmd_list[0]).stem.lower()
    if head in {"cmake", "ctest", "ninja"}:
        return True
    if head.startswith("python") and len(cmd_list) >= 2:
        script = Path(cmd_list[1]).name.lower()
        return script in {
            "capture_architecture_baseline.py",
            "run_architecture_acceptance.py",
            "verify_runtime_export.py",
        }
    return False


def run_step(
    command: Sequence[str],
    *,
    name: str,
    cwd: Path,
    inactivity_timeout: float = 120.0,
    max_total_timeout: float = 0.0,
    log_file: Path | None = None,
    shell_command: bool = False,
    tail_lines_count: int = 30,
    ensure_msvc_env: bool = False,
) -> StepResult:
    """Execute one command/step and kill its tree immediately after inactivity_timeout silence."""
    if inactivity_timeout <= 0.0:
        raise ValueError("inactivity_timeout must be positive")
    cmd_list = [str(c) for c in command]
    print(
        f"[WATCHDOG] START step='{name}' inactivity_timeout={inactivity_timeout:.1f}s "
        f"max_total={max_total_timeout:.1f}s cwd={cwd}",
        flush=True,
    )

    log_stream = None
    if log_file is not None:
        log_file.parent.mkdir(parents=True, exist_ok=True)
        log_stream = log_file.open("wb")

    popen_kwargs: dict = {
        "stdout": subprocess.PIPE,
        "stderr": subprocess.STDOUT,
        "cwd": str(cwd),
        "bufsize": 0,
    }
    if _should_inject_msvc_env(cmd_list, ensure_msvc_env):
        popen_kwargs["env"] = msvc_env.ensure_msvc_env()
    if os.name == "nt":
        popen_kwargs["creationflags"] = subprocess.CREATE_NEW_PROCESS_GROUP
    else:
        popen_kwargs["start_new_session"] = True

    started = time.monotonic()
    last_activity = started
    tail_lines: deque[str] = deque(maxlen=tail_lines_count)
    partial_line = ""

    def record_chunk(chunk: bytes) -> None:
        nonlocal partial_line
        sys.stdout.buffer.write(chunk)
        sys.stdout.buffer.flush()
        if log_stream is not None:
            log_stream.write(chunk)
            log_stream.flush()
        text = chunk.decode("utf-8", errors="replace").replace("\r\n", "\n").replace("\r", "\n")
        partial_line += text
        parts = partial_line.split("\n")
        partial_line = parts.pop()
        for line in parts:
            tail_lines.append(line)

    try:
        try:
            proc_arg: object = " ".join(cmd_list) if (shell_command and len(cmd_list) == 1) else cmd_list
            proc = subprocess.Popen(proc_arg, shell=shell_command, **popen_kwargs)
        except OSError as exc:
            msg = f"[WATCHDOG LAUNCH ERROR] step='{name}': {exc}\n"
            sys.stdout.write(msg)
            sys.stdout.flush()
            if log_stream is not None:
                log_stream.write(msg.encode("utf-8"))
                log_stream.flush()
            return StepResult(
                name=name,
                command=cmd_list,
                cwd=str(cwd),
                status="LAUNCH_ERROR",
                exit_code=EXIT_LAUNCH_ERROR,
                elapsed_seconds=round(time.monotonic() - started, 3),
                idle_seconds_at_exit=0.0,
                inactivity_timeout_seconds=inactivity_timeout,
                log_file=str(log_file) if log_file else None,
            )

        assert proc.stdout is not None
        out_q: queue.Queue[bytes | None] = queue.Queue()
        reader = threading.Thread(target=_reader_worker, args=(proc.stdout.fileno(), out_q), daemon=True)
        reader.start()

        eof_seen = False
        timed_out_kind: str | None = None
        idle_at_timeout = 0.0

        while True:
            now = time.monotonic()
            idle = now - last_activity
            total_elapsed = now - started

            if not eof_seen and idle >= inactivity_timeout:
                timed_out_kind = "INACTIVITY_TIMEOUT"
                idle_at_timeout = idle
                break
            if max_total_timeout > 0.0 and total_elapsed >= max_total_timeout:
                timed_out_kind = "TOTAL_TIMEOUT"
                idle_at_timeout = idle
                break

            wait_slice = min(0.25, max(0.01, inactivity_timeout - idle))
            if max_total_timeout > 0.0:
                wait_slice = min(wait_slice, max(0.01, max_total_timeout - total_elapsed))

            try:
                item = out_q.get(timeout=wait_slice)
            except queue.Empty:
                if eof_seen and proc.poll() is not None:
                    break
                continue

            if item is None:
                eof_seen = True
                break
            if item:
                last_activity = time.monotonic()
                record_chunk(item)

        if timed_out_kind is not None:
            kill_process_tree(proc)
            reader.join(timeout=1.0)
            while True:
                try:
                    leftover = out_q.get_nowait()
                except queue.Empty:
                    break
                if leftover:
                    record_chunk(leftover)
            if partial_line:
                tail_lines.append(partial_line)
                partial_line = ""
            exit_code = EXIT_INACTIVITY_TIMEOUT if timed_out_kind == "INACTIVITY_TIMEOUT" else EXIT_TOTAL_TIMEOUT
            summary = (
                f"\n[WATCHDOG TIMEOUT] step='{name}' reason={timed_out_kind} "
                f"idle={idle_at_timeout:.1f}s limit={inactivity_timeout:.1f}s "
                f"killed_pid={proc.pid}\n"
            )
            sys.stdout.write(summary)
            if tail_lines:
                sys.stdout.write(f"[WATCHDOG] Last {len(tail_lines)} lines before abort:\n")
                for line in tail_lines:
                    sys.stdout.write(f"  | {line}\n")
            sys.stdout.flush()
            if log_stream is not None:
                log_stream.write(summary.encode("utf-8", errors="replace"))
                log_stream.flush()
            return StepResult(
                name=name,
                command=cmd_list,
                cwd=str(cwd),
                status=timed_out_kind,
                exit_code=exit_code,
                elapsed_seconds=round(time.monotonic() - started, 3),
                idle_seconds_at_exit=round(idle_at_timeout, 3),
                inactivity_timeout_seconds=inactivity_timeout,
                log_file=str(log_file) if log_file else None,
            )

        reader.join(timeout=2.0)
        rc = proc.wait()
        while True:
            try:
                leftover = out_q.get_nowait()
            except queue.Empty:
                break
            if leftover:
                record_chunk(leftover)
        if partial_line:
            tail_lines.append(partial_line)
        elapsed = round(time.monotonic() - started, 3)
        idle_end = round(time.monotonic() - last_activity, 3)
        status = "PASS" if rc == 0 else "FAILED"
        print(f"[WATCHDOG] END step='{name}' status={status} exit={rc} elapsed={elapsed:.2f}s", flush=True)
        return StepResult(
            name=name,
            command=cmd_list,
            cwd=str(cwd),
            status=status,
            exit_code=int(rc),
            elapsed_seconds=elapsed,
            idle_seconds_at_exit=idle_end,
            inactivity_timeout_seconds=inactivity_timeout,
            log_file=str(log_file) if log_file else None,
        )
    finally:
        if log_stream is not None:
            log_stream.close()


def _parse_steps_file(path: Path, default_cwd: Path, default_timeout: float, default_max_total: float) -> list[dict]:
    data = json.loads(path.read_text(encoding="utf-8"))
    if not isinstance(data, list):
        raise ValueError("steps file must contain a JSON array of step objects")
    steps = []
    for idx, entry in enumerate(data):
        if not isinstance(entry, dict) or "command" not in entry:
            raise ValueError(f"step #{idx} must be an object with 'command'")
        cmd = entry["command"]
        if isinstance(cmd, str):
            cmd = shlex.split(cmd, posix=(os.name != "nt"))
        steps.append(
            {
                "name": str(entry.get("name", f"step_{idx + 1}")),
                "command": [str(x) for x in cmd],
                "cwd": Path(entry["cwd"]) if "cwd" in entry else default_cwd,
                "inactivity_timeout": float(entry.get("inactivity_timeout", default_timeout)),
                "max_total_timeout": float(entry.get("max_total_timeout", default_max_total)),
                "shell": bool(entry.get("shell", False)),
            }
        )
    return steps


def main(argv: Sequence[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument(
        "--inactivity-timeout",
        type=float,
        default=120.0,
        help="Abort immediately if a step emits no new log output for this many seconds (default: 120).",
    )
    parser.add_argument(
        "--max-total-timeout",
        type=float,
        default=0.0,
        help="Optional hard ceiling in seconds per step even while logging (default: 0 = disabled).",
    )
    parser.add_argument("--cwd", type=Path, default=Path.cwd(), help="Working directory (default: current directory).")
    parser.add_argument("--name", default="command", help="Step label for single-command mode.")
    parser.add_argument("--log-file", type=Path, help="Optional file to tee combined stdout/stderr logs in single-command mode.")
    parser.add_argument("--log-dir", type=Path, help="Optional directory to store per-step logs in multi-step mode.")
    parser.add_argument("--steps-file", type=Path, help="JSON array of steps [{name, command, cwd?, inactivity_timeout?}].")
    parser.add_argument("--report", type=Path, help="Optional JSON report path summarizing executed steps.")
    parser.add_argument("--shell", action="store_true", help="Execute command through the system shell.")
    parser.add_argument("--msvc-env", action="store_true", help="Ensure Windows MSVC x64 developer environment variables are present in the child process.")
    parser.add_argument("command", nargs=argparse.REMAINDER, help="Command to execute (prefix with '--' if flags collide).")
    args = parser.parse_args(argv)

    cmd = list(args.command)
    if cmd and cmd[0] == "--":
        cmd = cmd[1:]

    if args.steps_file and cmd:
        parser.error("specify either --steps-file or a trailing command, not both")
    if not args.steps_file and not cmd:
        parser.error("missing command or --steps-file")

    cwd = args.cwd.resolve()
    results: list[StepResult] = []
    final_rc = 0

    if args.steps_file:
        steps = _parse_steps_file(args.steps_file, cwd, args.inactivity_timeout, args.max_total_timeout)
        for idx, step in enumerate(steps):
            step_log = (args.log_dir / f"{idx + 1:02d}_{step['name']}.log") if args.log_dir else None
            res = run_step(
                step["command"],
                name=step["name"],
                cwd=step["cwd"],
                inactivity_timeout=step["inactivity_timeout"],
                max_total_timeout=step["max_total_timeout"],
                log_file=step_log,
                shell_command=step["shell"],
                ensure_msvc_env=args.msvc_env,
            )
            results.append(res)
            if res.exit_code != 0:
                final_rc = res.exit_code
                break
    else:
        step_log = args.log_file or ((args.log_dir / f"{args.name}.log") if args.log_dir else None)
        res = run_step(
            cmd,
            name=args.name,
            cwd=cwd,
            inactivity_timeout=args.inactivity_timeout,
            max_total_timeout=args.max_total_timeout,
            log_file=step_log,
            shell_command=args.shell,
            ensure_msvc_env=args.msvc_env,
        )
        results.append(res)
        final_rc = res.exit_code

    if args.report:
        args.report.parent.mkdir(parents=True, exist_ok=True)
        args.report.write_text(json.dumps([asdict(r) for r in results], indent=2), encoding="utf-8")

    return final_rc


if __name__ == "__main__":
    raise SystemExit(main())
