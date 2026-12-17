#!/bin/sh
# Verify the exact load arguments without touching host audio or loading code.
set -eu
HERE="$(cd "$(dirname "$0")/.." && pwd)"
TMP="$(mktemp -d)"
trap 'rm -rf "$TMP"' EXIT HUP INT TERM
export BASEOS_AUDIO_CONFIG="$TMP/config"
export BASEOS_AUDIO_MODULE="$TMP/module.ko"
export BASEOS_AUDIO_INSMOD="$TMP/insmod"
export BASEOS_AUDIO_TEST_ARGS="$TMP/args"
cat > "$TMP/insmod" <<'EOF'
#!/bin/sh
printf '%s\n' "$@" > "$BASEOS_AUDIO_TEST_ARGS"
exit "${BASEOS_AUDIO_TEST_FAIL:-0}"
EOF
chmod +x "$TMP/insmod"
loader="$HERE/userspace/overlay/usr/sbin/h700-speaker-amp-load"
sh "$loader"
[ ! -e "$TMP/args" ] # No module available: harmless skip.
touch "$TMP/module.ko"
check() {
    sh "$loader"
    retain=0
    [ "$1" != true ] || retain=1
    printf '%s\n' "$TMP/module.ko" apply=1 "headphone_pop_fix=$retain" > "$TMP/want"
    cmp "$TMP/want" "$TMP/args"
}
check false # Missing config.
printf 'hostname=rgsp\nmdns=true\n' > "$TMP/config"
check false # Missing key.
printf 'headphone_pop_fix=true\n' > "$TMP/config"
check true
printf 'headphone_pop_fix=false\n' > "$TMP/config"
check false
printf 'headphone_pop_fix=true\nheadphone_pop_fix=invalid\n' > "$TMP/config"
check false
printf 'headphone_pop_fix=$(touch %s)\n' "$TMP/injected" > "$TMP/config"
check false
[ ! -e "$TMP/injected" ]
export BASEOS_AUDIO_TEST_FAIL=7
status=0
sh "$loader" || status=$?
[ "$status" -eq 7 ]
# Verify baseos-init attaches the speaker amp synchronously before frontend
# handoff on every non-USB boot, and skips it in USB storage mode.
python3 - "$HERE/userspace/src/baseos-init.c" <<'PY'
from pathlib import Path
import sys
s = Path(sys.argv[1]).read_text()
non_usb = s[s.index('if (!usb_storage_mode) {'):s.index('char wifi_s[16], bt_s[16];')]
assert 'load_module("/lib/modules/h700_speaker_amp.ko", params)' in non_usb
assert 'headphone_pop_fix=%d' in non_usb
assert '/run/h700-speaker-amp.log' in non_usb
assert non_usb.index('resolve_config(conf_path)') < non_usb.index('h700_speaker_amp.ko')
assert non_usb.index('h700_speaker_amp.ko') < non_usb.index('spawn_system_cleanup(')
PY
echo 'h700-speaker-amp-load tests passed'
