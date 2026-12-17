"""Shared toolchain lookup and module loader helpers for bootloader builders."""
from __future__ import annotations

import importlib.util
import os
import shutil
from pathlib import Path


def find_clang() -> str:
    clang = os.environ.get("CLANG") or shutil.which("clang")
    if not clang:
        raise FileNotFoundError("clang not found; set CLANG or run inside bootloader container")
    return clang


def find_lld() -> Path:
    lld = os.environ.get("LLD") or shutil.which("ld.lld")
    if lld:
        return Path(lld)
    candidates = sorted((Path.home() / ".rustup/toolchains").glob("*/lib/rustlib/*/bin/gcc-ld/ld.lld"))
    if candidates:
        return candidates[-1]
    raise FileNotFoundError("ld.lld not found; install lld, set LLD, or run inside bootloader container")


def linker_env(lld: Path) -> dict[str, str]:
    env = dict(os.environ)
    for parent in lld.parents:
        if (parent / "lib/libLLVM.dylib").is_file():
            env["DYLD_LIBRARY_PATH"] = str(parent / "lib")
            break
    return env


def load_module(name: str, path: Path):
    spec = importlib.util.spec_from_file_location(name, path)
    loaded = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(loaded)
    return loaded
