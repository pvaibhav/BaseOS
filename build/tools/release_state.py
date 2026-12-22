"""Bind successful checks and published bytes to one BaseOS release candidate."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import tarfile
import zipfile

from device_profile import load_profiles

ROOT = Path(__file__).resolve().parents[2]
SHARED = ["unit", "docker", "prepared", "emulation"]
MODEL = ["test-boot-qemu.sh", "test-update-roundtrip.sh"]


def digest(path):
    with path.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def tree_hash(path):
    h = hashlib.sha256()
    for entry in sorted(path.rglob("*")):
        if "__pycache__" in entry.parts or entry.name == ".DS_Store":
            continue
        if entry.is_symlink():
            value = os.readlink(entry)
        elif entry.is_file():
            value = digest(entry)
        else:
            continue
        h.update(f"{entry.relative_to(path)}\0{entry.lstat().st_mode}\0{value}\0".encode())
    return h.hexdigest()


def candidate(root, targets, revision, build, tag, images):
    # Include dirty source files so two edits with the same git describe
    # output cannot share test results. Never fingerprint generated images.
    trees = ["bootloader", "build", "drivers", "rootfs", "tests", "licenses",
             "work/tools", "work/vulkan"]
    files = ["VERSION", "Makefile", "devices.json", "LICENSE", "THIRD-PARTY-LICENSES.md"]
    inputs = {name: tree_hash(root / name) for name in trees}
    inputs.update({name: digest(root / name) for name in files})
    for target in targets:
        for name in ["source.json", "stock-harvest.tar", "boot-prefix.img"]:
            path = root / "work" / target / name
            inputs[str(path.relative_to(root))] = digest(path)
    return dict(revision=revision, build=build, tag=tag, images=images.splitlines(),
                version=(root / "VERSION").read_text().strip(), inputs=inputs)


def write_json(path, data):
    tmp = path.with_suffix(".tmp")
    tmp.write_text(json.dumps(data, sort_keys=True, indent=2) + "\n")
    tmp.replace(path)


def products(work, target, version):
    base = f"baseos-{target}-{version}"
    return work / target / (base + ".img.zip"), work / target / (base + ".bosupd")


def record(work, target, version, build, key):
    zipped, payload = products(work, target, version)
    with zipfile.ZipFile(zipped) as archive:
        if archive.namelist() != [f"baseos-{target}.img"] or not archive.infolist()[0].file_size:
            raise ValueError(f"{target}: unexpected ZIP contents")
    with tarfile.open(payload, "r:") as archive:
        fields = dict(line.split("=", 1) for line in
                      archive.extractfile("manifest").read().decode().splitlines())
    if (fields["target"], fields["version"], fields["build"]) != (target, version, build):
        raise ValueError(f"{target}: wrong update identity")
    return dict(candidate=key, tests=MODEL, files={p.name: digest(p) for p in (zipped, payload)})


def matches(path, key, tests, files):
    try:
        data = json.loads(path.read_text())
        return data == dict(candidate=key, tests=tests, files={p.name: digest(p) for p in files})
    except (OSError, ValueError):
        return False


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("action", choices=["identify", "pending", "complete", "verify"])
    parser.add_argument("args", nargs="*")
    cmd = parser.parse_args()
    work = ROOT / "work"
    targets = [row["id"] for row in load_profiles()]
    if cmd.action == "identify":
        data = candidate(ROOT, targets, *cmd.args)
        key = hashlib.sha256(json.dumps(data, sort_keys=True).encode()).hexdigest()
        state = work / "release" / key
        state.mkdir(parents=True, exist_ok=True)
        write_json(state / "inputs.json", data)
        print(key)
        return
    key, *args = cmd.args
    state = work / "release" / key
    data = json.loads((state / "inputs.json").read_text())
    version = data["version"]
    if cmd.action == "complete":
        write_json(state / "shared.json", dict(candidate=key, tests=SHARED, files={}))
        for target in args:
            if target not in targets:
                parser.error("unknown target")
            result = record(work, target, version, data["build"], key)
            write_json(state / f"{target}.json", result)
    else:
        pending = []
        sums = []
        if not matches(state / "shared.json", key, SHARED, []):
            pending.append("shared")
        for target in targets:
            paths = products(work, target, version)
            path = state / f"{target}.json"
            if not matches(path, key, MODEL, paths):
                pending.append(target)
            else:
                for name, sha in json.loads(path.read_text())["files"].items():
                    sums.append(f"{sha}  {name}")
        if cmd.action == "pending":
            print(" ".join(pending))
        elif pending:
            raise SystemExit("Missing or changed release results: " + " ".join(pending))
        else:
            print("\n".join(sums))


if __name__ == "__main__":
    main()
