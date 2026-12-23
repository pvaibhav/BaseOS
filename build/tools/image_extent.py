#!/usr/bin/env python3
"""Read an exact range of 512-byte sectors for image verification."""
import argparse
import hashlib
import sys

SECTOR = 512
CHUNK = 1024 * 1024


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("action", choices=("copy", "sha256", "zero"))
    parser.add_argument("image")
    parser.add_argument("start", type=int)
    parser.add_argument("count", type=int)
    args = parser.parse_args()
    if args.start < 0 or args.count <= 0:
        parser.error("expected a nonnegative start sector and a positive sector count")

    digest = hashlib.sha256()
    zeros = bytes(CHUNK)
    with open(args.image, "rb") as image:
        image.seek(args.start * SECTOR)
        remaining = args.count * SECTOR
        while remaining:
            size = min(CHUNK, remaining)
            data = image.read(size)
            if len(data) != size:
                raise SystemExit(f"{args.image}: short read at byte {image.tell()}")
            if args.action == "copy":
                sys.stdout.buffer.write(data)
            elif args.action == "sha256":
                digest.update(data)
            elif data != zeros[:size]:
                raise SystemExit(f"{args.image}: nonzero data in extent at sector {args.start}")
            remaining -= size
    if args.action == "sha256":
        print(digest.hexdigest())


if __name__ == "__main__":
    main()
