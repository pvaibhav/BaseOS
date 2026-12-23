#!/usr/bin/env python3
"""Run the real scheduler and release checks with tiny, isolated model jobs."""
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]


class ReleaseTest(unittest.TestCase):
    def script(self, name, body):
        path = self.root / name
        path.write_text("#!/bin/sh\nset -eu\n" + body)
        path.chmod(0o755)

    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name)
        for d in ("bin", "build/scripts", "build/tools", "tests", "work/tools", "work/vulkan"):
            (self.root / d).mkdir(parents=True)
        for file in ("build/scripts/build-all.sh", "build/scripts/upload-draft.sh",
                     "build/tools/common.sh", "build/tools/docker-platform.sh",
                     "build/tools/device_profile.py", "build/tools/release_state.py"):
            shutil.copy2(ROOT / file, self.root / file)
        for file in ("Makefile", "LICENSE", "THIRD-PARTY-LICENSES.md", "VERSION"):
            (self.root / file).write_text("1.2.3")
        for file in ("build/docker/qemu/Dockerfile", "bootloader/Dockerfile", "build/docker/Dockerfile",
                     "tests/Dockerfile", "tests/emulation/requirements.txt"):
            (self.root / file).parent.mkdir(parents=True, exist_ok=True)
            (self.root / file).touch()
        self.script("bin/zip", "exit 1")
        profiles = json.loads((ROOT / "devices.json").read_text())["targets"][:3]
        (self.root / "devices.json").write_text(json.dumps(dict(schema=1, targets=profiles)))
        self.targets = [p["id"] for p in profiles]
        for target in self.targets:
            work = self.root / "work" / target
            work.mkdir()
            for name in ("boot-prefix.img", "stock-harvest.tar", "source.json"):
                (work / name).write_text("input")

        self.script("bin/docker", """
case "$1" in
  info) echo 4 ;;
  image) echo compiler ;;
  run)
    while [ "$1" != python3 ]; do shift; done
    shift
    exec "$PYTHON" "$@" ;;
  *) exit 2 ;;
esac
""")
        self.script("bin/git", """
case "$1" in
  -C) echo v1.2.3 ;;
  status) exit 0 ;;
  rev-parse) echo revision ;;
  *) exit 2 ;;
esac
""")
        for script in ("build-tools", "build-vulkan", "build-native-boot", "build-usb-audio-modules"):
            self.script("build/scripts/" + script + ".sh", "exit 0")
        self.script("build/tools/kbuild-4.9.sh", "exit 0")
        self.script("tests/run.sh", 'echo "$*" >>work/tests')
        self.script("build/scripts/build-target.sh", """
echo "$1" >> work/jobs
[ "$1" != "${FAIL:-}" ] || exit 9
[ "$1" != "${CHANGE:-}" ] || echo edit >> build/changed
"$PYTHON" - "$1" <<'MAKE'
import io, sys, tarfile, zipfile
target = sys.argv[1]
base = f"work/{target}/baseos-{target}-1.2.3"
with zipfile.ZipFile(base+".img.zip","w") as z:
    z.writestr(f"baseos-{target}.img", b"image")
with tarfile.open(base+".bosupd","w") as t:
    data = f"target={target}\\nversion=1.2.3\\nbuild=v1.2.3\\n".encode()
    entry = tarfile.TarInfo("manifest")
    entry.size = len(data)
    t.addfile(entry, io.BytesIO(data))
MAKE
""")
        self.script("bin/gh", """
case "$1 $2" in
  "release view") [ -z "${PUBLISHED:-}" ] && printf '123\\tv1.2.3\\n'; exit 0 ;;
  "api repos/"*) echo "${REMOTE:-revision}" ;;
  "api --paginate") cat work/remote ;;
  "release upload")
    echo "$3 $4 ${5:-}" >>work/uploads
    . build/tools/common.sh
    name="$(basename "$4")"
    awk -v n="$name" '$1!=n' work/remote > work/next
    printf '%s\\tsha256:%s\\n' "$name" "$(baseos_sha256_file "$4")" >>work/next
    mv work/next work/remote ;;
  *) exit 2 ;;
esac
""")

    def invoke(self, *args, ok=True, **env):
        result = subprocess.run(["build/scripts/build-all.sh", *args], cwd=self.root,
                                env=dict(env, PATH=str(self.root/"bin")+":"+os.environ["PATH"],
                                         PYTHON=sys.executable, JOBS="2"),
                                stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
        self.assertEqual(result.returncode == 0, ok, result.stdout)
        return result.stdout

    def test_retry_excludes_failed_model_and_rechecks_bytes(self):
        work = self.root / "work"
        bad = self.targets[1]
        payload = work / bad / f"baseos-{bad}-1.2.3.bosupd"
        payload.write_text("left over")
        self.invoke("--release", ok=False, FAIL=bad)
        self.assertFalse(list(work.glob("release/*/SHA256SUMS")))
        self.assertCountEqual((work/"jobs").read_text().splitlines(), self.targets)
        (work/"jobs").write_text("")
        self.invoke("--release")
        self.invoke("--release")
        self.assertEqual((work/"tests").read_text(), "unit docker prepared emulation\n")
        self.assertEqual((work/"jobs").read_text().splitlines(), [bad])
        payload.write_text("damaged")
        self.invoke("--release", ok=False, FAIL=bad)
        self.assertFalse(list(work.glob("release/*/SHA256SUMS")))
        (work/"jobs").write_text("")
        self.invoke("--release")
        self.assertEqual((work/"jobs").read_text().splitlines(), [bad])
        self.assertEqual(len(next(work.glob("release/*/SHA256SUMS")).read_text().splitlines()), 6)

    def test_reject_changed_inputs_and_duplicate_targets(self):
        self.invoke("--release", self.targets[0], ok=False)
        self.invoke(self.targets[0], self.targets[0], ok=False)
        self.assertIn("inputs changed", self.invoke("--release", ok=False, CHANGE=self.targets[0]))
        self.assertFalse(list(self.root.glob("work/release/*/SHA256SUMS")))
        self.assertFalse(list(self.root.glob("work/release/*/shared.json")))

    def test_draft_only_and_upload_only_missing_or_mismatched_bytes(self):
        work = self.root / "work"
        self.invoke("--release")
        (work/"remote").write_text("")
        self.invoke("--upload-draft", ok=False, PUBLISHED="1")
        self.invoke("--upload-draft", ok=False, REMOTE="moved")
        self.assertFalse((work/"uploads").exists())
        self.invoke("--upload-draft")
        self.assertEqual(len((work/"uploads").read_text().splitlines()), 6)
        (work/"uploads").write_text("")
        self.invoke("--upload-draft")
        self.assertEqual((work/"uploads").read_text(), "")
        lines = (work/"remote").read_text().splitlines()
        (work/"remote").write_text(lines[0].split()[0] + "\tsha256:invalid\n")
        self.invoke("--upload-draft", ok=False)
        self.assertEqual((work/"uploads").read_text(), "")
        lines[1] = lines[1].split()[0] + "\tsha256:" + "0"*64
        (work/"remote").write_text("\n".join(lines[1:])+"\n")
        self.invoke("--upload-draft")
        calls = (work/"uploads").read_text().splitlines()
        self.assertEqual(len(calls), 2)
        self.assertEqual(sum("--clobber" in call for call in calls), 1)


if __name__ == "__main__":
    unittest.main(verbosity=2)
