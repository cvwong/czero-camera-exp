#!/bin/bash
# Checks for the cz-camera launcher: tmux guard, missing app and dispatch.
# Run: bash tests/cz-camera.sh
set -u
unset TMUX
HERE="$(cd "$(dirname "$0")" && pwd)"
CZ="$HERE/../cz-camera"
WORK=$(mktemp -d)
trap 'rm -rf "$WORK"' EXIT
MINISTUB="$WORK/cz-minicam"
printf '#!/bin/sh\necho MINICAM RAN\n' > "$MINISTUB"; chmod +x "$MINISTUB"
NOEXEC="$WORK/cz-minicam-noexec"
printf '#!/bin/sh\nexit 0\n' > "$NOEXEC"; chmod 0644 "$NOEXEC"

fail=0
ok()  { printf 'PASS: %s\n' "$1"; }
bad() { printf 'FAIL: %s\n' "$1"; fail=1; }

echo "=== tmux guard runs before dispatch ==="
out=$(TMUX=/tmp/fake,1,0 CZ_CAMERA_MINICAM="$MINISTUB" bash "$CZ" 2>&1); rc=$?
[ "$rc" = 1 ] && ok "inside tmux it refuses with exit 1" || bad "tmux guard exit was $rc"
case "$out" in *"Leave tmux first"*) ok "and says why" ;; *) bad "no tmux guidance: $out" ;; esac
case "$out" in *"MINICAM RAN"*) bad "cz-minicam was reached inside tmux" ;;
    *) ok "cz-minicam is not reached inside tmux" ;; esac

echo "=== missing or non-executable cz-minicam is reported ==="
out=$(CZ_CAMERA_MINICAM="$WORK/missing" bash "$CZ" 2>&1); rc=$?
[ "$rc" = 1 ] && ok "missing cz-minicam exits 1" || bad "missing-app exit was $rc"
case "$out" in *"cz-minicam not installed"*) ok "and reports it" ;; *) bad "no message: $out" ;; esac
out=$(CZ_CAMERA_MINICAM="$NOEXEC" bash "$CZ" 2>&1); rc=$?
[ "$rc" = 1 ] && ok "non-executable cz-minicam exits 1" || bad "non-executable exit was $rc"

echo "=== installed cz-minicam is executed ==="
out=$(CZ_CAMERA_MINICAM="$MINISTUB" bash "$CZ" 2>&1); rc=$?
[ "$rc" = 0 ] && ok "cz-camera exits with cz-minicam's status" || bad "dispatch exit was $rc"
case "$out" in *"MINICAM RAN"*) ok "output comes from cz-minicam" ;;
    *) bad "dispatch output: $out" ;; esac

echo
if [ "$fail" = 0 ]; then echo "CZ-CAMERA OK"; else echo "CZ-CAMERA PROBLEM"; exit 1; fi
