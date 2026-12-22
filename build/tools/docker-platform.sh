# Shared Docker platform helpers for BaseOS build scripts.
# Source from a script that has set HERE to the repository root:
#   . "$HERE/build/tools/docker-platform.sh"
#
# BASEOS_DOCKER_PLATFORM_HOST  — this machine's CPU (no QEMU when possible)
# BASEOS_DOCKER_PLATFORM_AARCH64 — device/userspace arch for the handheld

BASEOS_DOCKER_PLATFORM_AARCH64=linux/arm64

case "$(uname -m)" in
  arm64|aarch64) BASEOS_DOCKER_PLATFORM_HOST=linux/arm64 ;;
  x86_64|amd64)  BASEOS_DOCKER_PLATFORM_HOST=linux/amd64 ;;
  *)
    echo "unsupported host architecture: $(uname -m)" >&2
    exit 1
    ;;
esac

# USB audio preparation returns an absolute build directory to the host.
baseos_python() {
  mkdir -p "$HERE/work"
  docker run --rm --platform "$BASEOS_DOCKER_PLATFORM_HOST" \
    -v "$HERE":"$HERE":ro -v "$HERE/work":"$HERE/work" -w "$HERE" \
    python:3.12-slim python3 -B "$@"
}

baseos_build_id() {
  if [ -n "${BASEOS_BUILD_ID:-}" ]; then
    printf '%s\n' "$BASEOS_BUILD_ID"
    return
  fi
  # macOS ships a git stub that prompts to install Command Line Tools.
  if [ "$(uname -s)" = Darwin ] && [ "$(command -v git)" = /usr/bin/git ] &&
      ! xcode-select -p >/dev/null 2>&1; then
    echo unknown
    return
  fi
  git -C "$HERE" describe --always --dirty 2>/dev/null || echo unknown
}

# Portable file size in bytes. BSD/macOS stat spells this -f %z and GNU/Linux
# -c %s; GNU stat's -f means filesystem, so the two cannot share one form.
file_size() {
  case "$(uname -s)" in
    Darwin|*BSD) stat -f %z "$1" ;;
    *)           stat -c %s "$1" ;;
  esac
}

# Cache images by CPU and the files used to build them.
baseos_image() (
  stage="$1"
  platform="${2:-$BASEOS_DOCKER_PLATFORM_HOST}"
  . "$HERE/build/tools/common.sh"
  set --
  case "$stage" in
    qemu) context="$HERE/build/docker/qemu" ;;
    h700-boot) context="$HERE/bootloader" ;;
    tests) context="$HERE/tests" ;;
    *) context="$HERE/build/docker"; set -- --target "$stage" ;;
  esac
  if [ "$stage" = tests ]; then
    hash="$(cat "$context/Dockerfile" "$context/emulation/requirements.txt" | baseos_sha256_stdin)"
  else
    hash="$(baseos_sha256_file "$context/Dockerfile")"
  fi
  image="baseos-$stage:${platform#linux/}-$hash"
  if ! docker image inspect "$image" >/dev/null 2>&1; then
    docker build --platform "$platform" "$@" -t "$image" "$context" >&2 || exit 1
  fi
  printf '%s\n' "$image"
)
