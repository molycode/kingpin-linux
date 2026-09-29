#!/bin/bash
# Build payload/kp_compat.so, the shim shipped in the user package.
#
#   tools/build-shim.sh
#
# Built in Ubuntu 20.04: linked against glibc 2.34 or later the shim will not load on older
# systems, while 20.04's glibc 2.31 gives it a GLIBC_2.17 floor.

set -u

IMAGE="ubuntu:20.04@sha256:8feb4d8ca5354def3d8fce243717141ce31e2c428701f6682bd2fafe15388214"

MAX_GLIBC="2.17"

if [ -t 1 ]; then
	C_DIM=$(printf '\033[2m'); C_B=$(printf '\033[1m'); C_OFF=$(printf '\033[0m')
	C_OK=$(printf '\033[32m'); C_WARN=$(printf '\033[33m'); C_ERR=$(printf '\033[31m')
else
	C_DIM=""; C_B=""; C_OFF=""; C_OK=""; C_WARN=""; C_ERR=""
fi
case "${LANG:-}${LC_ALL:-}" in
	*UTF-8*|*utf8*|*UTF8*) G_OK="✓"; G_WARN="!"; G_ERR="✗" ;;
	*) G_OK="-"; G_WARN="!"; G_ERR="x" ;;
esac

die()  { printf '\n%s%s %s%s\n' "$C_ERR" "$G_ERR" "$*" "$C_OFF" >&2; exit 1; }
ok()   { printf '  %s%s%s %s\n' "$C_OK" "$G_OK" "$C_OFF" "$*"; }
note() { printf '  %s%s%s\n' "$C_DIM" "$*" "$C_OFF"; }

command -v docker >/dev/null 2>&1 || die "docker is required to build the shim"
command -v readelf >/dev/null 2>&1 || die "readelf is required to check the result"
ROOT=$(git rev-parse --show-toplevel 2>/dev/null) || die "not inside the repository"
cd "$ROOT" || die "cannot enter $ROOT"

OUT="payload/kp_compat.so"
[ -f shim/kp_compat.c ] || die "shim/kp_compat.c is missing"

printf '\n%sBuilding the shim%s\n' "$C_B" "$C_OFF"
note "$IMAGE"

APT_OUT="/dev/null"
[ -n "${KP_VERBOSE:-}" ] && APT_OUT="/dev/stderr"

# Read-only mount and the result on stdout: a root container must not leave root-owned files.
docker run --rm -i \
	-v "$ROOT/shim:/src:ro" \
	-e APT_OUT="$APT_OUT" \
	"$IMAGE" \
	/bin/sh -c '
		set -e
		export DEBIAN_FRONTEND=noninteractive
		apt-get update -qq > "$APT_OUT" 2>&1
		apt-get install -y -qq gcc-multilib make > "$APT_OUT" 2>&1
		cp -r /src /build
		cd /build
		make clean >/dev/null 2>&1 || true
		make >&2
		cat kp_compat.so
	' > "$OUT.tmp" || { rm -f "$OUT.tmp"; die "the container build failed - re-run with KP_VERBOSE=1"; }

[ -s "$OUT.tmp" ] || { rm -f "$OUT.tmp"; die "the container produced nothing"; }

FLOOR=$(readelf -V "$OUT.tmp" 2>/dev/null | grep -oE 'GLIBC_[0-9.]+' | sort -uV | tail -1)
[ -n "$FLOOR" ] || { rm -f "$OUT.tmp"; die "cannot read the glibc version needs of the build"; }

if [ "$FLOOR" != "GLIBC_$MAX_GLIBC" ]; then
	rm -f "$OUT.tmp"
	die "built floor is $FLOOR, expected GLIBC_$MAX_GLIBC - the build host was too new"
fi

mv "$OUT.tmp" "$OUT" || die "cannot write $OUT"
chmod 644 "$OUT"

ok "$OUT  $(stat -c%s "$OUT") bytes  floor $FLOOR"
readelf -d "$OUT" | grep NEEDED | sed -E 's/.*\[(.*)\]/\1/' | while read -r n; do note "needs $n"; done
