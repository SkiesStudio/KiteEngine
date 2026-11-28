"""Shared Windows MSVC x64 developer environment bootstrap for Ninja CLI tools."""
from __future__ import annotations

import os
from pathlib import Path
import shutil
import subprocess

_CACHED_ENV_DELTA: tuple[dict[str, str], list[str]] | None = None


def has_active_msvc_env(env: dict[str, str] | None = None) -> bool:
    source = env if env is not None else os.environ
    has_inc = any(k.upper() == "INCLUDE" and v for k, v in source.items())
    has_lib = any(k.upper() == "LIB" and v for k, v in source.items())
    path_val = next((v for k, v in source.items() if k.upper() == "PATH"), "")
    return has_inc and has_lib and (shutil.which("cl", path=path_val) is not None)


def find_vcvars64() -> Path | None:
    for pf_var in ("ProgramFiles(x86)", "ProgramFiles"):
        pf = os.environ.get(pf_var)
        if not pf:
            continue
        vswhere = Path(pf) / "Microsoft Visual Studio" / "Installer" / "vswhere.exe"
        if vswhere.is_file():
            proc = subprocess.run(
                [
                    str(vswhere),
                    "-latest",
                    "-products",
                    "*",
                    "-requires",
                    "Microsoft.VisualStudio.Component.VC.Tools.x86.x64",
                    "-property",
                    "installationPath",
                ],
                capture_output=True,
                text=True,
                check=False,
            )
            if proc.returncode == 0 and proc.stdout.strip():
                install_path = Path(proc.stdout.strip().splitlines()[0].strip())
                candidate = install_path / "VC" / "Auxiliary" / "Build" / "vcvars64.bat"
                if candidate.is_file():
                    return candidate

    for pf_var in ("ProgramFiles", "ProgramFiles(x86)"):
        pf = os.environ.get(pf_var)
        if not pf:
            continue
        for year in ("2022", "18", "2019"):
            for edition in ("Community", "Professional", "Enterprise", "BuildTools"):
                candidate = Path(pf) / "Microsoft Visual Studio" / year / edition / "VC" / "Auxiliary" / "Build" / "vcvars64.bat"
                if candidate.is_file():
                    return candidate
    return None


def _resolve_msvc_delta() -> tuple[dict[str, str], list[str]]:
    global _CACHED_ENV_DELTA
    if _CACHED_ENV_DELTA is not None:
        return _CACHED_ENV_DELTA

    vcvars = find_vcvars64()
    if vcvars is None:
        raise RuntimeError("Unable to locate Visual Studio vcvars64.bat for Ninja/MSVC builds")

    probe_env = dict(os.environ)
    probe_env["VSCMD_SKIP_SENDTELEMETRY"] = "1"
    proc = subprocess.run(
        f'cmd.exe /u /d /s /c ""{vcvars}" >nul 2>&1 && set"',
        capture_output=True,
        env=probe_env,
        check=False,
    )
    if proc.returncode != 0:
        raise RuntimeError(f"vcvars64.bat failed with exit code {proc.returncode}")

    text = proc.stdout.decode("utf-16-le", errors="replace").lstrip("\ufeff")
    captured: dict[str, str] = {}
    for line in text.splitlines():
        if not line or line.startswith("=") or "=" not in line:
            continue
        key, value = line.split("=", 1)
        if key:
            captured[key] = value

    upper_base = {k.upper(): v for k, v in os.environ.items()}
    delta: dict[str, str] = {}
    prepend_paths: list[str] = []
    for k, v in captured.items():
        uk = k.upper()
        if uk == "PATH":
            existing_set = {p.lower() for p in upper_base.get("PATH", "").split(os.pathsep) if p}
            prepend_paths = [p for p in v.split(os.pathsep) if p and p.lower() not in existing_set]
        elif upper_base.get(uk) != v:
            delta[k] = v

    _CACHED_ENV_DELTA = (delta, prepend_paths)
    return _CACHED_ENV_DELTA


def ensure_msvc_env(base_env: dict[str, str] | None = None) -> dict[str, str]:
    """Return a copy of `base_env` (or os.environ) with MSVC x64 tools on Windows."""
    env = dict(base_env if base_env is not None else os.environ)
    if os.name != "nt" or has_active_msvc_env(env):
        return env

    delta, prepend_paths = _resolve_msvc_delta()
    upper_to_key = {k.upper(): k for k in env}
    for k, v in delta.items():
        target_key = upper_to_key.get(k.upper(), k)
        env[target_key] = v
        upper_to_key[k.upper()] = target_key

    path_key = upper_to_key.get("PATH", "PATH")
    existing_parts = [p for p in env.get(path_key, "").split(os.pathsep) if p]
    seen = set()
    merged_parts: list[str] = []
    for p in [*prepend_paths, *existing_parts]:
        norm = p.lower()
        if norm not in seen:
            seen.add(norm)
            merged_parts.append(p)
    env[path_key] = os.pathsep.join(merged_parts)
    return env


def read_cmake_generator(build_dir: Path) -> str:
    cache = build_dir / "CMakeCache.txt"
    if not cache.is_file():
        return ""
    for line in cache.read_text(encoding="utf-8", errors="replace").splitlines():
        if line.startswith("CMAKE_GENERATOR:INTERNAL="):
            return line.split("=", 1)[1].strip()
    return ""
