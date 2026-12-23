#!/usr/bin/env python3
"""Verify BaseOS license files, third-party notices, and rootfs license wiring."""
import argparse
from pathlib import Path
import sys
import tarfile

ROOT = Path(__file__).resolve().parent.parent

REPO_LICENSES = [
    "licenses/gpl-2.0/COPYING",
    "licenses/busybox/LICENSE",
    "licenses/musl/COPYRIGHT",
    "licenses/openssl/LICENSE.txt",
    "licenses/ca-certificates/MPL-2.0.txt",
    "licenses/zlib/LICENSE",
    "licenses/freetype/LICENSE.TXT",
    "licenses/freetype/FTL.TXT",
    "licenses/libpng/LICENSE",
    "licenses/bzip2/LICENSE",
    "licenses/brotli/LICENSE",
    "licenses/expat/COPYING",
    "rootfs/assets/OFL.txt",
]

TOOL_LICENSES = [
    "dropbear/LICENSE",
    "bash/COPYING",
    "curl/COPYING",
    "e2fsprogs/NOTICE",
    "openssh/LICENCE",
    "ewdb/LICENSE",
    "ewdb/NOTICE",
    "libdaemon/LICENSE",
    "avahi/LICENSE",
]

ROOTFS_LICENSES = [
    "baseos/LICENSE",
    "baseos/THIRD-PARTY-LICENSES.md",
    "gpl-2.0/COPYING",
    "busybox/LICENSE",
    "bash/COPYING",
    "dropbear/LICENSE",
    "openssh/LICENCE",
    "curl/COPYING",
    "openssl/LICENSE.txt",
    "ca-certificates/MPL-2.0.txt",
    "e2fsprogs/NOTICE",
    "ewdb/LICENSE",
    "ewdb/NOTICE",
    "avahi/LICENSE",
    "libdaemon/LICENSE",
    "musl/COPYRIGHT",
    "zlib/LICENSE",
    "freetype/LICENSE.TXT",
    "freetype/FTL.TXT",
    "libpng/LICENSE",
    "bzip2/LICENSE",
    "brotli/LICENSE",
    "expat/COPYING",
    "lexend/OFL.txt",
    "mesa-panvk/LICENSE",
    "mesa-panvk/THIRD_PARTY_NOTICES.md",
    "vulkan-loader/LICENSE.txt",
]


def check_text_file(path: Path) -> str:
    assert path.is_file(), f"missing file: {path}"
    data = path.read_bytes()
    assert len(data) > 0, f"empty file: {path}"
    text = data.decode("utf-8")
    head = text[:200].lower()
    assert "<!doctype" not in head and "<html" not in head, f"looks like HTML, not license text: {path}"
    return text


def check_repo() -> None:
    license_text = check_text_file(ROOT / "LICENSE")
    assert "MIT License" in license_text, "LICENSE must be MIT License"
    assert "Prashant Vaibhav" in license_text, "LICENSE missing copyright holder"

    notices = check_text_file(ROOT / "THIRD-PARTY-LICENSES.md")
    for required in [
        "MIT License",
        "GPL-2.0",
        "BusyBox",
        "GNU Bash",
        "Dropbear",
        "OpenSSH",
        "curl",
        "OpenSSL",
        "Mozilla CA certificates",
        "e2fsprogs",
        "ewdb",
        "Avahi",
        "libdaemon",
        "Mesa PanVK",
        "Vulkan-Loader",
        "U-Boot SPL",
        "musl",
        "zlib",
        "FreeType",
        "libpng",
        "bzip2",
        "Brotli",
        "Expat",
        "Lexend",
        "Anbernic",
    ]:
        assert required in notices, f"THIRD-PARTY-LICENSES.md missing mention of {required}"

    for rel in REPO_LICENSES:
        check_text_file(ROOT / rel)

    readme = check_text_file(ROOT / "README.md")
    assert "## License" in readme, "README.md missing ## License section"
    assert "(LICENSE)" in readme, "README.md missing link to LICENSE"
    assert "(THIRD-PARTY-LICENSES.md)" in readme, "README.md missing link to THIRD-PARTY-LICENSES.md"

    # Every out-of-tree kernel module in drivers/kernel-modules/h700-* must declare GPL-2.0.
    modules = sorted((ROOT / "drivers/kernel-modules").glob("h700-*/*.c"))
    assert modules, "expected out-of-tree kernel module sources in drivers/kernel-modules/h700-*"
    for mod in modules:
        src = mod.read_text(encoding="utf-8")
        assert "SPDX-License-Identifier: GPL-2.0" in src, f"{mod} missing GPL-2.0 SPDX header"
        assert 'MODULE_LICENSE("GPL")' in src, f"{mod} missing MODULE_LICENSE(\"GPL\")"

    build_tools = (ROOT / "build/scripts/build-tools.sh").read_text(encoding="utf-8")
    for lic in TOOL_LICENSES:
        assert lic in build_tools, f"build-tools.sh does not handle {lic}"

    build_rootfs = (ROOT / "build/scripts/build-rootfs.sh").read_text(encoding="utf-8")
    for lic in ROOTFS_LICENSES:
        assert lic in build_rootfs, f"build-rootfs.sh does not assert {lic}"


def check_rootfs_tar(path: Path) -> None:
    assert path.is_file(), f"rootfs archive not found: {path}"
    with tarfile.open(path, "r") as tf:
        members = {}
        for m in tf.getmembers():
            norm = m.name.lstrip("./")
            members[norm] = m
    for lic in ROOTFS_LICENSES:
        key = f"usr/share/licenses/{lic}"
        assert key in members, f"{path}: missing {key}"
        assert members[key].isfile() and members[key].size > 0, f"{path}: {key} is empty or not a regular file"


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument(
        "--check-rootfs",
        type=Path,
        help="also verify that a built rootfs.tar contains every required /usr/share/licenses entry",
    )
    args = parser.parse_args()
    check_repo()
    if args.check_rootfs is not None:
        check_rootfs_tar(args.check_rootfs)
        print(f"PASS: repo license checks and {args.check_rootfs} ({len(ROOTFS_LICENSES)} bundled notices)")
    else:
        print(f"PASS: repo license checks ({len(REPO_LICENSES)} static texts, {len(TOOL_LICENSES)} built tool notices)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
