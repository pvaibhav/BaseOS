"""LZ4-HC compression wrapped in the BaseOS BOL4 frame header."""
from __future__ import annotations

import ctypes
import ctypes.util
import struct


def fnv(data: bytes) -> int:
    value = 2166136261
    for byte in data:
        value = ((value ^ byte) * 16777619) & 0xFFFFFFFF
    return value


def frame(block: bytes, output_size: int) -> bytes:
    return struct.pack("<4I", 0x344C4F42, len(block), output_size, fnv(block)) + block


def _load_liblz4() -> ctypes.CDLL:
    candidates = [
        ctypes.util.find_library("lz4"),
        "liblz4.so.1",
        "liblz4.so",
        "/opt/homebrew/opt/lz4/lib/liblz4.dylib",
        "/usr/local/opt/lz4/lib/liblz4.dylib",
    ]
    for candidate in candidates:
        if not candidate:
            continue
        try:
            return ctypes.CDLL(candidate)
        except OSError:
            continue
    raise OSError("liblz4 not found; install liblz4-dev (Linux) or brew install lz4 (macOS)")


def compress(payload: bytes) -> bytes:
    lib = _load_liblz4()
    lib.LZ4_compressBound.argtypes = [ctypes.c_int]
    lib.LZ4_compress_HC.argtypes = [
        ctypes.c_void_p,
        ctypes.c_void_p,
        ctypes.c_int,
        ctypes.c_int,
        ctypes.c_int,
    ]
    capacity = lib.LZ4_compressBound(len(payload))
    output = ctypes.create_string_buffer(capacity)
    size = lib.LZ4_compress_HC(payload, output, len(payload), capacity, 12)
    if size <= 0:
        raise RuntimeError("LZ4 compression failed")
    return frame(output.raw[:size], len(payload))
