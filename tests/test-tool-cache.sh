#!/bin/sh
# Run the real cache driver against tiny recipes and simulated compiler images.
set -eu
HERE="$(cd "$(dirname "$0")/.." && pwd)"
tmp="$(mktemp -d)"
trap 'rm -rf "$tmp"' EXIT
cd "$tmp"
mkdir -p build/scripts build/tools build/docker rootfs/src/init bin
cp "$HERE/build/scripts/build-tools.sh" build/scripts/
cp "$HERE/build/tools/tools-stamp.sh" "$HERE/build/tools/docker-platform.sh" "$HERE/build/tools/common.sh" build/tools/
touch build/docker/Dockerfile rootfs/src/init/config.h
export PATH="$tmp/bin:$PATH"
cat >bin/docker <<'DOCKER'
#!/bin/sh
[ "$1 $2" = "image inspect" ] || exit 1
case "$*" in
  *--format*golang*) echo "${GO_ID:-go1}" ;;
  *--format*) echo image ;;
esac
DOCKER
cat >bin/file <<'FILE'
#!/bin/sh
echo 'ELF aarch64 statically linked'
FILE
chmod +x bin/*

cat >build/scripts/build-upstream-tools.sh <<'UPSTREAM'
echo upstream >> calls
for name in $BASEOS_UPSTREAM_TOOLS; do
  touch "$TOOLS/$name"
  chmod +x "$TOOLS/$name"
done
echo ca > "$TOOLS/ca-certificates.crt"
for name in $licenses; do
  mkdir -p "$TOOLS/licenses/${name%/*}"
  echo license > "$TOOLS/licenses/$name"
done
UPSTREAM
cat >build/scripts/build-local-tools.sh <<'LOCAL'
echo local >> calls
[ -z "${FAIL_LOCAL:-}" ] || exit 1
for name in $BASEOS_LOCAL_TOOLS; do
  touch "$TOOLS/$name"
  chmod +x "$TOOLS/$name"
done
LOCAL

expect() {
  : > calls
  build/scripts/build-tools.sh >build.log 2>&1 || { cat build.log >&2; exit 1; }
  actual="$(cat calls)"
  [ "$actual" = "$1" ] || { echo "expected '$1', got '$actual'" >&2; exit 1; }
  build/tools/tools-stamp.sh | cmp - work/tools/.stamp
}

expect 'upstream
local'
expect ''
echo changed > rootfs/src/init/config.h
expect local
echo source > rootfs/src/new.c
expect local
echo '# new version' >> build/scripts/build-upstream-tools.sh
expect upstream
export GO_ID=go2
expect upstream
rm work/tools/licenses/avahi/LICENSE
expect upstream
echo '# recipe edit' >> build/scripts/build-local-tools.sh
if FAIL_LOCAL=1 build/scripts/build-tools.sh >/dev/null 2>&1; then
  echo "a failed local compile reported success" >&2
  exit 1
fi
if build/tools/tools-stamp.sh | cmp -s - work/tools/.stamp; then
  echo "a failed compile left a complete stamp" >&2
  exit 1
fi
expect local
rm work/tools/baseos-init
expect local
