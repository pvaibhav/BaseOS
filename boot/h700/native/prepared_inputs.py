"""Extract and verify prepared boot-prefix inputs for a target model."""
from __future__ import annotations

import hashlib
import struct
import zlib
from pathlib import Path

ROOT = Path(__file__).resolve().parents[3]


def sha(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def file_sha(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as stream:
        for chunk in iter(lambda: stream.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def prepared_inputs(target: str, contract: dict) -> tuple[dict, dict[str, bytes]]:
    directory = ROOT / "work" / target
    image_path = directory / "boot-prefix.img"
    with image_path.open("rb") as stream:
        prefix = stream.read(1024 * 1024)
        assert prefix[512:520] == b"EFI PART"
        header = bytearray(prefix[512:1024])
        header_size, header_crc = struct.unpack_from("<II", header, 12)
        assert 92 <= header_size <= 512
        struct.pack_into("<I", header, 16, 0)
        assert zlib.crc32(header[:header_size]) == header_crc
        table_lba, count, entry_size = struct.unpack_from("<QII", prefix, 584)
        assert 3 <= count <= 128 and entry_size == 128
        table = prefix[table_lba * 512:table_lba * 512 + count * entry_size]
        assert len(table) == count * entry_size
        assert zlib.crc32(table) == struct.unpack_from("<I", prefix, 600)[0]
        partitions = []
        for index in range(count):
            entry = table[index * entry_size:(index + 1) * entry_size]
            if any(entry[:16]):
                first, last = struct.unpack_from("<QQ", entry, 32)
                partitions.append({
                    "number": index + 1,
                    "name": entry[56:128].decode("utf-16-le").rstrip("\0"),
                    "first_lba": first,
                    "last_lba": last,
                })
        env_entry = table[2 * entry_size:3 * entry_size]
        assert env_entry[56:128].decode("utf-16-le").rstrip("\0") == "env"
        env_first, env_last = struct.unpack_from("<QQ", env_entry, 32)
        assert (env_last - env_first + 1) * 512 >= 131072
        stream.seek(env_first * 512)
        env = stream.read(131072)
    assert len(env) == 131072
    assert zlib.crc32(env[4:]) == struct.unpack_from("<I", env)[0]
    boot0 = prefix[8192:8192 + 65536]
    assert sha(boot0) == contract["boot0_sha256"]
    candidates = []
    for candidate in contract["dram_candidates"]:
        offset = int(candidate["offset"], 0)
        words = struct.pack("<32I", *(int(word, 0) for word in candidate["words"]))
        assert boot0[offset:offset + 128] == words
        candidates.append({
            "offset": candidate["offset"],
            "type": candidate["type"],
            "clock_mhz": candidate["clock_mhz"],
            "sha256": sha(words),
        })
    provenance = {
        "source_image": str(image_path.relative_to(ROOT)),
        "source_image_bytes": image_path.stat().st_size,
        "source_image_sha256": file_sha(image_path),
        "extents": {
            "prefix.bin": {"offset": 0, "bytes": len(prefix), "sha256": sha(prefix)},
            "boot0.bin": {"offset": 8192, "bytes": len(boot0), "sha256": sha(boot0)},
            "env.bin": {"offset": env_first * 512, "bytes": len(env), "sha256": sha(env)},
        },
        "gpt_header_crc_valid": True,
        "gpt_table_crc_valid": True,
        "environment_crc_valid": True,
        "partitions": partitions,
        "dram_candidates": candidates,
    }
    return provenance, {"prefix.bin": prefix, "boot0.bin": boot0, "env.bin": env}
