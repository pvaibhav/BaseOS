#!/usr/bin/env python3
"""Exercise cache script gates with real manifests and tiny prepared archives."""

import hashlib
import io
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tarfile
import tempfile
import unittest


REPO = Path(__file__).resolve().parents[1]


class PreparedCacheTests(unittest.TestCase):
    def setUp(self):
        temporary = tempfile.TemporaryDirectory()
        self.addCleanup(temporary.cleanup)
        self.root = Path(temporary.name)
        self.prepared = self.root / "build/manifest/prepared"
        self.prepared.mkdir(parents=True)
        shutil.copytree(REPO / "build/docker", self.root / "build/docker")
        (self.root / "build/tools").mkdir(parents=True)
        (self.root / "build/prepare").mkdir(parents=True)
        for filename in ("cache-pack.sh", "fetch-prepared.sh"):
            shutil.copy2(REPO / "build/prepare" / filename, self.root / "build/prepare" / filename)
        for filename in (
            "common.sh", "device_profile.py", "docker-platform.sh", "prepare_stock.py",
            "source_manifest.py", "kernel_gzip.py", "fdt_edit.py", "verify_harvest.py",
        ):
            shutil.copy2(REPO / "build/tools" / filename, self.root / "build/tools" / filename)
        profiles = json.loads((REPO / "devices.json").read_text())
        profiles["targets"] = profiles["targets"][:1]
        self.target = profiles["targets"][0]["id"]
        (self.root / "devices.json").write_text(json.dumps(profiles))
        (self.root / "build/manifest/harvest.list").write_text("/usr/lib32/libmali.so.0\n")
        self.work = self.root / "work" / self.target
        self.work.mkdir(parents=True)
        self.payload = self.root / "payload"
        self.payload.mkdir()
        self.bundle = self.root / "bundle.tar.zst"
        self.bundle.write_bytes(b"synthetic bundle; Docker extraction is stubbed")
        checksum = hashlib.sha256(self.bundle.read_bytes()).hexdigest()
        (self.prepared / "bundle.sha256").write_text(f"{checksum}  {self.bundle.name}\n")
        (self.prepared / "bundle.url").write_text("https://example.invalid/bundle\n")
        self.bin = self.root / "bin"
        self.bin.mkdir()
        # Isolate transport/compression; all source and harvest verification is real.
        self.executable(self.bin / "docker", """#!/bin/sh
set -eu
[ "$1" = image ] && exit 0
[ "$1" = run ] || exit 1
while [ "$#" -gt 0 ]; do
    if [ "$1" = python3 ]; then
        shift
        exec "$TEST_PYTHON" "$@"
    fi
    shift
done
touch "$TEST_ROOT/archive-called"
cp "$TEST_ROOT/payload/boot-prefix.img" "$TEST_WORK/boot-prefix.img"
cp "$TEST_ROOT/payload/stock-harvest.tar" "$TEST_WORK/stock-harvest.tar"
""")
        self.executable(self.root / "build/prepare/verify-target.sh", "#!/bin/sh\nexit 0\n")
        self.executable(self.bin / "python3", "#!/bin/sh\nexit 127\n")
        self.env = dict(os.environ, PATH=f"{self.bin}:{os.environ['PATH']}",
                        TEST_PYTHON=sys.executable, TEST_ROOT=str(self.root), TEST_WORK=str(self.work))

    @staticmethod
    def executable(path, content):
        path.write_text(content)
        path.chmod(0o755)

    def make_payload(self, complete):
        (self.payload / "boot-prefix.img").write_bytes(b"boot prefix")
        with tarfile.open(self.payload / "stock-harvest.tar", "w") as archive:
            if complete:
                member = tarfile.TarInfo("usr/lib32/libmali.so.0")
                member.size = 1
                archive.addfile(member, io.BytesIO(b"x"))
        record = {"schema": 1, "provenance": "stockmod-image", "target": self.target,
                  "layout": {"partitions": [{"name": "special"}]}}
        for filename, key in (("boot-prefix.img", "boot_prefix"),
                              ("stock-harvest.tar", "harvest")):
            data = (self.payload / filename).read_bytes()
            record[key] = {"size": len(data), "sha256": hashlib.sha256(data).hexdigest()}
        (self.prepared / f"{self.target}.json").write_text(json.dumps(record))

    def install_payload(self):
        for filename in ("boot-prefix.img", "stock-harvest.tar"):
            shutil.copy2(self.payload / filename, self.work / filename)
        shutil.copy2(self.prepared / f"{self.target}.json", self.work / "source.json")

    def run_script(self, script, *args, **environment):
        return subprocess.run([str(self.root / script), *args], env=self.env | environment,
                              text=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)

    def test_current_complete_cache_is_a_noop(self):
        self.make_payload(complete=True)
        self.install_payload()
        result = self.run_script("build/prepare/fetch-prepared.sh", self.target)
        self.assertEqual(result.returncode, 0, result.stdout)
        self.assertIn("up to date:", result.stdout)
        self.assertFalse((self.root / "archive-called").exists())

    def test_matching_hashes_cannot_hide_incomplete_harvest(self):
        self.make_payload(complete=False)
        self.install_payload()
        result = self.run_script("build/prepare/fetch-prepared.sh", "--from", str(self.bundle), self.target)
        self.assertNotEqual(result.returncode, 0, result.stdout)
        self.assertNotIn("up to date:", result.stdout)
        self.assertTrue((self.root / "archive-called").exists())
        self.assertIn("missing required paths", result.stdout)
        self.assertIn("libmali.so.0", result.stdout)

    def test_restored_complete_harvest_passes(self):
        self.make_payload(complete=True)
        (self.work / "rootfs.tar").write_bytes(b"stale rootfs")
        result = self.run_script("build/prepare/fetch-prepared.sh", "--from", str(self.bundle), self.target)
        self.assertEqual(result.returncode, 0, result.stdout)
        self.assertIn("harvest paths OK:", result.stdout)
        self.assertFalse((self.work / "rootfs.tar").exists())

    def test_pack_rejects_incomplete_harvest_with_or_without_full_gates(self):
        self.make_payload(complete=False)
        self.install_payload()
        for skip in ("0", "1"):
            with self.subTest(skip_verify=skip):
                result = self.run_script("build/prepare/cache-pack.sh", "20260914", BASEOS_SKIP_VERIFY=skip)
                self.assertNotEqual(result.returncode, 0, result.stdout)
                self.assertIn("missing required paths", result.stdout)
                self.assertFalse((self.root / "archive-called").exists())


if __name__ == "__main__":
    unittest.main()
