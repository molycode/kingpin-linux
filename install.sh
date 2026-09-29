#!/bin/bash
#
# install.sh - build a native Linux Kingpin install from a Windows game directory.
#
#   ./install.sh [--dedicated] [<windows-install-dir> <target-dir>]
#   ./install.sh --check
set -u

HERE="$(cd "$(dirname "$(readlink -f "$0")")" && pwd)"
DEDICATED=""
CHECK_ONLY=""
ARGS=()
for a in "$@"; do
	case "$a" in
		--dedicated) DEDICATED=1 ;;
		--check) CHECK_ONLY=1 ;;
		*) ARGS+=("$a") ;;
	esac
done
SRC="${ARGS[0]-}"
DST="${ARGS[1]-}"

if [ -t 1 ] && [ -z "${NO_COLOR:-}" ]; then
	C_DIM=$(printf '\033[2m'); C_B=$(printf '\033[1m'); C_OFF=$(printf '\033[0m')
	C_OK=$(printf '\033[32m'); C_WARN=$(printf '\033[33m'); C_ERR=$(printf '\033[31m')
	C_ACC=$(printf '\033[36m')
else
	C_DIM=""; C_B=""; C_OFF=""; C_OK=""; C_WARN=""; C_ERR=""; C_ACC=""
fi
case "${LC_ALL:-${LC_CTYPE:-${LANG:-}}}" in
	*UTF-8*|*utf8*|*UTF8*) G_STEP="▸"; G_OK="✓"; G_WARN="!"; G_ERR="✗" ;;
	*) G_STEP=">"; G_OK="-"; G_WARN="!"; G_ERR="x" ;;
esac

die() {
	printf '\n%s%s %s%s\n' "$C_ERR" "$G_ERR" "$*" "$C_OFF" >&2
	[ -n "${DST_CREATED:-}" ] && printf '  %sremove %s before retrying%s\n' "$C_DIM" "$DST" "$C_OFF" >&2
	exit 1
}
step() { printf '\n%s%s %s%s\n' "$C_B" "$G_STEP" "$*" "$C_OFF"; }
ok()   { printf '  %s%s%s %s\n' "$C_OK" "$G_OK" "$C_OFF" "$*"; }
warn() { printf '  %s%s %s%s\n' "$C_WARN" "$G_WARN" "$*" "$C_OFF"; }

# A folder dragged into a terminal arrives quoted or with its spaces escaped.
clean_path() {
	local p=$1
	p=${p#"${p%%[![:space:]]*}"}
	p=${p%"${p##*[![:space:]]}"}
	case "$p" in
		\'*\') p=${p#\'}; p=${p%\'} ;;
		\"*\") p=${p#\"}; p=${p%\"} ;;
		*) p=${p//\\ / } ;;
	esac
	case "$p" in
		"~") p=$HOME ;;
		"~/"*) p="$HOME/${p#\~/}" ;;
	esac
	printf '%s\n' "$p"
}

usable_target() {
	[ ! -e "$1" ] && return 0
	[ -d "$1" ] && [ -z "$(ls -A "$1" 2>/dev/null)" ]
}

# The engine builds <dir>/main/gamei386.so in an unbounded 128-byte buffer: 127 - 17.
MAX_DST_LEN=110

# run-game.sh runs from the resolved path, so that is the one that has to fit.
resolved_len() {
	local p
	p=$(readlink -f "$1" 2>/dev/null) || p=$1
	printf '%s' "${#p}"
}

dst_fits() {
	[ "$(resolved_len "$1")" -le "$MAX_DST_LEN" ]
}

# Asked before the prerequisite check, which depends on the answer.
choose_mode() {
	local reply

	printf '\n%s  Kingpin: Life of Crime%s  %s- native Linux%s\n' "$C_B" "$C_OFF" "$C_DIM" "$C_OFF"
	printf '%s  Your game copy is only read. A separate native install is built from it,\n' "$C_DIM"
	printf '  so Steam or Wine keep working exactly as they do now.%s\n\n' "$C_OFF"

	if [ -z "$DEDICATED" ]; then
		printf 'Installing:\n'
		printf '  1) %sKingpin, to play%s\n' "$C_ACC" "$C_OFF"
		printf '  2) %sA dedicated server%s %s- no graphics or sound%s\n' \
			"$C_ACC" "$C_OFF" "$C_DIM" "$C_OFF"
		while :; do
			printf '\n%sWhich?%s [1] ' "$C_B" "$C_OFF"
			read -r reply || die "no choice given"
			case "${reply:-1}" in
				1) break ;;
				2) DEDICATED=1; break ;;
				*) printf '  %sthere is no choice %s - type 1 or 2%s\n' "$C_WARN" "$reply" "$C_OFF" ;;
			esac
		done
	fi
	printf '\n'
}

choose_paths() {
	local labels=() paths=() label path reply i
	while IFS="$(printf '\t')" read -r label path; do
		labels+=("$label")
		paths+=("$path")
	done < <("$HERE/tools/detect-install.sh" 2>/dev/null)

	if [ "${#paths[@]}" -gt 0 ]; then
		printf 'Found:\n'
		for i in $(seq 0 $(( ${#paths[@]} - 1 ))); do
			printf '  %d) %-14s %s\n' "$(( i + 1 ))" "${labels[$i]}" "${paths[$i]}"
		done
		printf '\n%sCopy the game from which?%s [1, or type a path] ' "$C_B" "$C_OFF"
		read -r reply
		reply=${reply:-1}
		case "$reply" in
			*[!0-9]*|"") SRC=$(clean_path "$reply") ;;
			*)
				[ "$reply" -ge 1 ] && [ "$reply" -le "${#paths[@]}" ] \
					|| die "there is no choice $reply"
				SRC=${paths[$(( reply - 1 ))]}
				;;
		esac
	else
		printf 'No Kingpin install found automatically - Steam, GOG and Wine were checked.\n'
		printf 'Path to your Kingpin directory: '
		read -r reply
		SRC=$(clean_path "$reply")
	fi

	local default_dst="$HOME/Games/Kingpin" shown_dst="~/Games/Kingpin"
	while :; do
		printf '%sInstall the native copy to%s [%s, or type a path] ' "$C_B" "$C_OFF" "$shown_dst"
		read -r reply
		DST=$(clean_path "${reply:-$default_dst}")

		case "$DST" in
			/*) ;;
			*)
				printf '  %s%s is a relative path%s\n' "$C_WARN" "$DST" "$C_OFF"
				printf '  %sIt would be created inside %s%s\n' "$C_DIM" "$PWD" "$C_OFF"
				printf '  %sType a full path, starting with / or ~%s\n' "$C_DIM" "$C_OFF"
				continue ;;
		esac

		if ! dst_fits "$DST"; then
			printf '  %s%s is too long (%s characters, limit %s)%s\n' \
				"$C_WARN" "$DST" "$(resolved_len "$DST")" "$MAX_DST_LEN" "$C_OFF"
			printf '  %sThe engine would crash on start, saying nothing. Pick a shorter path.%s\n' \
				"$C_DIM" "$C_OFF"
			continue
		fi

		usable_target "$DST" && break

		printf '  %s%s is not empty%s\n' "$C_WARN" "$DST" "$C_OFF"
		printf '  %sPick an empty folder, or name one to create inside it.%s\n' "$C_DIM" "$C_OFF"
		printf '  %sNew folder name%s [Enter to type a different path] ' "$C_B" "$C_OFF"
		read -r reply
		[ -n "$reply" ] || continue

		if usable_target "$DST/$reply"; then
			if dst_fits "$DST/$reply"; then
				DST="$DST/$reply"
				break
			fi
			printf '  %s%s/%s is too long (%s characters, limit %s)%s\n' \
				"$C_WARN" "$DST" "$reply" "$(resolved_len "$DST/$reply")" "$MAX_DST_LEN" "$C_OFF"
			continue
		fi
		printf '  %s%s/%s is not empty either%s\n' "$C_WARN" "$DST" "$reply" "$C_OFF"
	done

	if [ -z "$DEDICATED" ]; then
		printf '%sAdd a desktop entry, so it starts from the menu?%s [Y/n] ' "$C_B" "$C_OFF"
		read -r reply
		case "$reply" in
			[Nn]*) WANT_DESKTOP=0 ;;
			*) WANT_DESKTOP=1 ;;
		esac
	fi
	printf '\n'
}

# An unattended run writes nothing outside its target.
WANT_DESKTOP=${KP_DESKTOP_ENTRY:-0}

# Started from a file manager: no terminal to ask in or print to, so open one.
if [ -z "$CHECK_ONLY" ] && [ -z "$SRC" ] && [ -z "$DST" ] && [ ! -t 0 ] && [ -z "${KP_IN_TERMINAL:-}" ]; then
	SELF=$(readlink -f "$0")
	for t in x-terminal-emulator gnome-terminal konsole xfce4-terminal mate-terminal \
	         kitty alacritty foot xterm; do
		command -v "$t" >/dev/null 2>&1 || continue
		case "$t" in
			gnome-terminal) exec "$t" -- env KP_IN_TERMINAL=1 "$SELF" ;;
			*) exec "$t" -e env KP_IN_TERMINAL=1 "$SELF" ;;
		esac
	done
	echo "install.sh needs a terminal. Open one and run:" >&2
	echo "    $SELF" >&2
	exit 1
fi

if [ -n "${KP_IN_TERMINAL:-}" ]; then
	trap 'printf "\n%sPress Enter to close this window.%s " "$C_DIM" "$C_OFF"; read -r _ || true' EXIT
fi

INTERACTIVE=""
if [ -z "$CHECK_ONLY" ] && [ -z "$SRC" ] && [ -z "$DST" ] && [ -t 0 ]; then
	INTERACTIVE=1
	choose_mode
fi

PAYLOAD="$HERE/payload"

# The plain lib directories are 32-bit only on some distributions, so the ELF class is checked.
LIB32_DIRS="/usr/lib/i386-linux-gnu /lib/i386-linux-gnu /usr/lib32 /lib32 /usr/lib /lib"

is_elf32() { [ "$(od -An -tu1 -j4 -N1 "$1" 2>/dev/null | tr -d ' ')" = 1 ]; }

find_lib32() {
	local d p
	for d in $LIB32_DIRS; do
		p=$(find "$d" -maxdepth 1 -name "$1" -print -quit 2>/dev/null)
		if [ -n "$p" ] && is_elf32 "$p"; then
			printf '%s\n' "$p"
			return 0
		fi
	done
	return 1
}

pkg_manager() {
	if command -v apt-get >/dev/null 2>&1; then
		echo apt
	elif command -v dnf >/dev/null 2>&1; then
		echo dnf
	elif command -v zypper >/dev/null 2>&1; then
		echo zypper
	elif command -v pacman >/dev/null 2>&1; then
		echo pacman
	fi
}

# Never libgl1-mesa-glx or libasound2: Ubuntu 24.04 and Debian 13 no longer have either.
pkgs_for() {
	case "$1 $2" in
		"apt libc.so.6")            echo "libc6:i386" ;;
		"apt libX11.so.6")          echo "libx11-6:i386" ;;
		"apt libXext.so.6")         echo "libxext6:i386" ;;
		# libgl1 is only the dispatcher: without the mesa pair the renderer finds no device.
		"apt libGL.so.1")           echo "libgl1:i386 libglx-mesa0:i386 libgl1-mesa-dri:i386" ;;
		"apt libpulse-simple.so.0") echo "libpulse0:i386" ;;

		"dnf libc.so.6")            echo "glibc.i686" ;;
		"dnf libX11.so.6")          echo "libX11.i686" ;;
		"dnf libXext.so.6")         echo "libXext.i686" ;;
		"dnf libGL.so.1")           echo "mesa-libGL.i686 mesa-dri-drivers.i686" ;;
		"dnf libpulse-simple.so.0") echo "pulseaudio-libs.i686" ;;

		"zypper libc.so.6")            echo "glibc-32bit" ;;
		"zypper libX11.so.6")          echo "libX11-6-32bit" ;;
		"zypper libXext.so.6")         echo "libXext6-32bit" ;;
		"zypper libGL.so.1")           echo "Mesa-libGL1-32bit" ;;
		"zypper libpulse-simple.so.0") echo "libpulse0-32bit" ;;

		"pacman libc.so.6")            echo "lib32-glibc" ;;
		"pacman libX11.so.6")          echo "lib32-libx11" ;;
		"pacman libXext.so.6")         echo "lib32-libxext" ;;
		"pacman libGL.so.1")           echo "lib32-mesa" ;;
		"pacman libpulse-simple.so.0") echo "lib32-libpulse" ;;
	esac
}

lib32_hint() {
	local mgr pkgs p lib
	mgr=$(pkg_manager)
	pkgs=""
	for lib in "$@"; do
		for p in $(pkgs_for "$mgr" "$lib"); do
			case " $pkgs " in
				*" $p "*) ;;
				*) pkgs="$pkgs $p" ;;
			esac
		done
	done

	if [ -z "$pkgs" ]; then
		echo "     install the 32-bit builds of: $*"
		return
	fi

	case "$mgr" in
		apt)
			if ! dpkg --print-foreign-architectures 2>/dev/null | grep -qx i386; then
				echo "     sudo dpkg --add-architecture i386 && sudo apt update"
			fi
			echo "     sudo apt install$pkgs" ;;
		dnf)    echo "     sudo dnf install$pkgs" ;;
		zypper) echo "     sudo zypper install$pkgs" ;;
		pacman)
			if ! grep -q '^[[:space:]]*\[multilib\]' /etc/pacman.conf 2>/dev/null; then
				echo "     enable the [multilib] repository in /etc/pacman.conf, then:"
			fi
			echo "     sudo pacman -S$pkgs" ;;
	esac
}

step "Checking prerequisites"
MISSING_LIBS=""
MISSING_SOUND=""
MISSING_TOOLS=""
LIBS="libX11.so.6 libXext.so.6 libGL.so.1"
SOUND_LIB="libpulse-simple.so.0"
if [ -n "$DEDICATED" ]; then
	# The engine alone links only libdl, libm and libc, all part of 32-bit glibc.
	LIBS="libc.so.6"
	SOUND_LIB=""
fi
for lib in $LIBS; do
	find_lib32 "$lib" >/dev/null || MISSING_LIBS="$MISSING_LIBS $lib"
done

if [ -n "$SOUND_LIB" ] && ! find_lib32 "$SOUND_LIB" >/dev/null; then
	MISSING_SOUND="$SOUND_LIB"
fi

for t in sha256sum python3 script; do
	command -v "$t" >/dev/null || MISSING_TOOLS="$MISSING_TOOLS $t"
done

if [ -n "$MISSING_LIBS" ]; then
	echo "   missing 32-bit libraries:$MISSING_LIBS"
else
	ok "32-bit runtime present"
fi

if [ -n "$MISSING_TOOLS" ]; then
	echo "   missing tools:$MISSING_TOOLS"
else
	ok "required tools present"
fi

if [ -n "$MISSING_SOUND" ]; then
	warn "the game will be silent - $MISSING_SOUND is missing"
fi

if [ -n "$MISSING_LIBS" ] || [ -n "$MISSING_SOUND" ]; then
	lib32_hint $MISSING_LIBS $MISSING_SOUND
fi

if [ -n "$MISSING_LIBS" ] || [ -n "$MISSING_TOOLS" ]; then
	die "install those first"
fi

if [ -n "$CHECK_ONLY" ]; then
	if [ -n "$MISSING_SOUND" ]; then
		printf '\n%s%s this machine can run the game, but it will have no sound%s\n' \
			"$C_WARN" "$G_WARN" "$C_OFF"
	else
		printf '\n%s%s this machine has everything it needs%s\n' "$C_OK" "$G_OK" "$C_OFF"
	fi
	exit 0
fi

if [ -n "$INTERACTIVE" ]; then
	choose_paths
fi

[ -n "$SRC" ] && [ -n "$DST" ] || die "usage: $0 [--dedicated] <windows-install-dir> <target-dir>"
[ -d "$SRC" ] || die "no such directory: $SRC"
[ -e "$SRC/main/pak0.pak" ] || [ -e "$SRC/main/Pak0.pak" ] \
	|| die "$SRC does not look like a Kingpin install (no main/pak0.pak)"
case "$DST" in
	/*) ;;
	*) die "target must be a full path, starting with /: $DST" ;;
esac
dst_fits "$DST" \
	|| die "$DST is too long ($(resolved_len "$DST") characters, limit $MAX_DST_LEN) - the engine would crash on start"
usable_target "$DST" || die "$DST is not empty - give a new folder, or an empty one"

if [ -z "$DEDICATED" ]; then
	step "Detecting your display"
	NATIVE=$("$HERE/tools/detect-display.sh" 2>/dev/null || true)
	NATIVE_W=0; NATIVE_H=0; HAVE_NATIVE=
	BOOT_W=0; BOOT_H=0; BOOT_INDEX=6
	case "$NATIVE" in
		[0-9]*x[0-9]*) NATIVE_W=${NATIVE%x*}; NATIVE_H=${NATIVE#*x}; HAVE_NATIVE=1 ;;
	esac
	if [ -n "$HAVE_NATIVE" ]; then
		BOOT_W=$NATIVE_W; BOOT_H=$NATIVE_H
		if [ "$NATIVE_W" -ge 1920 ] && [ "$NATIVE_H" -ge 1080 ]; then
			BOOT_W=1920; BOOT_H=1080
		fi
		# Index 6 is the native mode; repointing 5 to the same size would list it twice.
		if [ "$BOOT_W" != "$NATIVE_W" ] || [ "$BOOT_H" != "$NATIVE_H" ]; then
			BOOT_INDEX=5
		fi
		ok "${NATIVE_W}x${NATIVE_H} - first run boots into a ${BOOT_W}x${BOOT_H} window"
	else
		ok "not detected - keeping the stock 4:3 modes (set KP_RESOLUTION=WxH to override)"
	fi
fi
if [ -n "$DEDICATED" ]; then
	HAVE_NATIVE=""
fi

step "Checking the payload"
PAYLOAD_NEEDS="kingpin.x86 ref_glx.so gamei386.so kingpin.png kp_compat.so run-game.sh run-server.sh"
[ -n "$DEDICATED" ] && PAYLOAD_NEEDS="kingpin.x86 gamei386.so run-server.sh"
for f in $PAYLOAD_NEEDS; do
	[ -f "$PAYLOAD/$f" ] || die "payload/$f is missing - this install is incomplete"
done
if [ -n "$DEDICATED" ]; then
	ok "engine and game library present"
else
	ok "engine, renderer and game library present"
fi

step "Copying your game data to $DST"
[ -d "$SRC/main" ] || die "no main/ in $SRC"
mkdir -p "$DST" || die "cannot create $DST"
DST_CREATED=1
cp -a "$SRC/main" "$DST/main" || die "copy failed"
# The source may be read-only - a backup, or a mounted CD - and cp -a preserves that.
chmod -R u+w "$DST" || die "cannot make $DST writable"
rm -f "$DST/main/gamex86.dll"
ok "$(find "$DST" -type f | wc -l) files"
ok "$SRC was only read - nothing in it was modified"

step "Installing the game library"
cp "$PAYLOAD/gamei386.so" "$DST/main/" || die "cannot install game library"
chmod +x "$DST/main/gamei386.so"
ok "our build, with the fixes listed in the README"

if [ -n "$DEDICATED" ]; then
	step "Applying our patches to the engine"
else
	step "Applying our patches to the engine and renderer"
fi
# The boot window's aspect, not the monitor's: they differ on 16:10 and 21:9 displays.
FOV=90
if [ -n "$HAVE_NATIVE" ]; then
	FOV=$(python3 "$HERE/tools/aspect-fov.py" "$BOOT_W" "$BOOT_H")
fi
PATCH_ARGS="--gun-fov $FOV"
if [ -n "$HAVE_NATIVE" ]; then
	PATCH_ARGS="$PATCH_ARGS --fullscreen-mode ${NATIVE_W}x${NATIVE_H}"
	if [ "$BOOT_INDEX" = 5 ]; then
		PATCH_ARGS="$PATCH_ARGS --default-mode ${BOOT_W}x${BOOT_H}"
	fi
fi
patch_binary() {
	local what=$1
	shift
	local log
	log=$("$@" 2>&1) || { printf '%s\n' "$log" >&2; die "patching the $what failed"; }
	[ -n "${KP_VERBOSE:-}" ] && printf '%s\n' "$log" >&2
	printf '%s' "$log" | sed -n 's/^bytes changed: \([0-9]*\)$/\1/p'
}

# shellcheck disable=SC2086
N_ENGINE=$(patch_binary "engine" \
	python3 "$HERE/patches/kp-patch.py" "$PAYLOAD/kingpin.x86" -o "$DST/kingpin.x86" $PATCH_ARGS)
chmod +x "$DST/kingpin.x86"
# Not ref_gl.so: the 1999 release's other renderer is svgalib-only and cannot load here.
if [ -z "$DEDICATED" ]; then
	N_REND=$(patch_binary "renderer" \
		python3 "$HERE/patches/kp-patch.py" --target renderer "$PAYLOAD/ref_glx.so" -o "$DST/ref_glx.so")
	chmod +x "$DST/ref_glx.so"
fi
if [ -n "$HAVE_NATIVE" ]; then
	ok "engine: $N_ENGINE bytes, matched to ${NATIVE_W}x${NATIVE_H} and fov $FOV"
else
	ok "engine: $N_ENGINE bytes"
fi
[ -z "$DEDICATED" ] && ok "renderer: $N_REND byte"
[ -n "${KP_VERBOSE:-}" ] || printf '  %severy changed byte is listed by patches/kp-patch.py --list%s\n' "$C_DIM" "$C_OFF"

step "Fixing asset names for a case-sensitive filesystem"
folded=0; clashed=0
# Not a pipe: a piped while runs in a subshell and loses the counts.
while IFS= read -r -d '' p; do
	d=$(dirname "$p"); b=$(basename "$p"); l=$(printf '%s' "$b" | tr 'A-Z' 'a-z')
	if [ "$b" = "$l" ]; then
		continue
	elif [ -e "$d/$l" ]; then
		clashed=$((clashed+1))
	else
		mv -- "$p" "$d/$l" && folded=$((folded+1))
	fi
done < <(find "$DST/main" -depth -name '*[A-Z]*' -print0 2>/dev/null)
ok "case-folded $folded names"
[ "$clashed" -gt 0 ] && echo "   warning: $clashed name(s) already existed in lowercase and were left alone" >&2

# The game library asks for these by their mixed-case names, which the fold above lowercased.
n=0
for p in models/actors/runt/R_king_Pstl.mdx models/actors/runt/L_king_Pstl.mdx \
         models/actors/runt/R_pstl.mdx models/actors/runt/L_pstl.mdx \
         models/actors/thug/R_pstl.mdx models/actors/thug/L_pstl.mdx \
         models/actors/thug_sit/R_pstl.mdx models/actors/thug_sit/L_pstl.mdx \
         models/props/player/bodyP.mdx models/props/player/headP.mdx \
         models/props/player/legsP.mdx models/props/train_jump/bodyP.mdx \
         models/props/train_jump/headP.mdx models/props/train_jump/legsP.mdx; do
	l=$(printf '%s' "$p" | tr 'A-Z' 'a-z')
	if [ -f "$DST/main/$l" ] && [ ! -e "$DST/main/$p" ]; then
		ln -s "$(basename "$l")" "$DST/main/$p" && n=$((n+1))
	fi
done
ok "linked $n uppercase asset names"

if [ -z "$DEDICATED" ]; then
	step "Adjusting zoom aliases for your aspect ratio"
	if [ -n "$HAVE_NATIVE" ] && [ -f "$DST/main/autoexec.cfg" ]; then
		python3 "$HERE/tools/aspect-fov.py" "$BOOT_W" "$BOOT_H" \
			--file "$DST/main/autoexec.cfg" >/dev/null 2>&1
		ok "any fov in autoexec.cfg rescaled to match"
	else
		ok "nothing to adjust"
	fi
fi

if [ -z "$DEDICATED" ]; then
	step "Wiring up the runtime"
	# The engine dlopens the unversioned name, so give it one next to the binary.
	GL=$(find_lib32 libGL.so.1)
	[ -n "$GL" ] || die "no 32-bit libGL.so.1 found"
	ln -sfn "$GL" "$DST/libGL.so"
	# The engine loads renderers only from the path named here.
	printf '%s\n' "$DST" > "$DST/kingpin.conf"
	ok "libGL.so -> $GL"
fi

if [ -z "$DEDICATED" ]; then
	step "Seeding first-run settings"
	MODE=3
	if [ -n "$HAVE_NATIVE" ]; then
		# gl_mode is an index into the mode table (0..6), not an entry's mode field.
		MODE=$BOOT_INDEX
	fi

	set_cvar() {
		if grep -qE "^set $1 " "$DST/main/config.cfg"; then
			sed -i "s|^set $1 .*|set $1 \"$2\"|" "$DST/main/config.cfg"
		else
			printf 'set %s "%s"\n' "$1" "$2" >> "$DST/main/config.cfg"
		fi
	}

	if [ ! -f "$DST/main/config.cfg" ]; then
		cat > "$DST/main/config.cfg" <<-CFG
	set gl_mode "$MODE"
	set vid_fullscreen "0"
	set sensitivity "5.5"
	set _windowed_mouse "1"
	set fov "$FOV"
	set rate "25000"
	CFG
		ok "mode $MODE, fov $FOV (matched to the window's aspect) - all changeable in Options"
	else
		# A copied config's gl_mode and fov belong to another display; everything else is kept.
		set_cvar gl_mode "$MODE"
		set_cvar fov "$FOV"
		added=
		while read -r name value; do
			[ -n "$name" ] || continue
			if ! grep -qE "^set $name " "$DST/main/config.cfg"; then
				set_cvar "$name" "$value"
				added="$added $name"
			fi
		done <<-DEFAULTS
			vid_fullscreen 0
			sensitivity 5.5
			_windowed_mouse 1
			rate 25000
		DEFAULTS
		ok "kept your config.cfg; set mode $MODE and fov $FOV for this display"
		[ -n "$added" ] && ok "added missing defaults:$added"
	fi
fi

step "Writing the launchers"
cp "$PAYLOAD/run-server.sh" "$DST/run-server.sh" || die "cannot write the server launcher"
chmod +x "$DST/run-server.sh"
ok "$DST/run-server.sh"

if [ -z "$DEDICATED" ]; then
	cp "$PAYLOAD/kp_compat.so" "$DST/" || die "cannot install the shim"
	cp "$PAYLOAD/run-game.sh" "$DST/run-game.sh" || die "cannot write the launcher"
	chmod +x "$DST/run-game.sh"
	ok "$DST/run-game.sh"
fi

if [ -z "$DEDICATED" ] && [ "$WANT_DESKTOP" = 1 ]; then
	step "Adding a desktop entry"
	APPS="${XDG_DATA_HOME:-$HOME/.local/share}/applications"
	mkdir -p "$APPS" || die "cannot create $APPS"
	ICON="applications-games"
	if cp "$PAYLOAD/kingpin.png" "$DST/kingpin.png" 2>/dev/null; then
		ICON="$DST/kingpin.png"
	else
		warn "no icon in the payload - using the desktop's generic one"
	fi
	cat > "$APPS/kingpin-native.desktop" <<DESKTOP
[Desktop Entry]
Type=Application
Name=Kingpin: Life of Crime
Comment=Native Linux, no Wine or Proton
Exec="$DST/run-game.sh"
Path=$DST
Icon=$ICON
Terminal=false
Categories=Game;ActionGame;
StartupWMClass=Kingpin
DESKTOP
	chmod +x "$APPS/kingpin-native.desktop"
	command -v update-desktop-database >/dev/null 2>&1 \
		&& update-desktop-database "$APPS" >/dev/null 2>&1
	ok "$APPS/kingpin-native.desktop"
fi

step "Smoke test"
cd "$DST" || die "cannot enter $DST"

# The engine segfaults without a controlling pty, so every check runs under script(1).
# Without -f, script(1) buffers the log that the waits below watch.
SCRIPT_FLUSH=""
script -f -qec true /dev/null >/dev/null 2>&1 && SCRIPT_FLUSH="-f"

# The client reads its console from its window, not stdin, so it is stopped, not told to quit.
run_client() {
	local marker=$1 ceiling=$2 fallback=$3 log spid n
	log=$(mktemp)
	# A background job reading the terminal would steal the next answer and get SIGTTIN.
	timeout "$(( ceiling + 5 ))" script $SCRIPT_FLUSH -qec "./run-game.sh" "$log" </dev/null >/dev/null 2>&1 &
	spid=$!
	if [ -n "$SCRIPT_FLUSH" ]; then
		n=0
		while [ "$n" -lt "$(( ceiling * 10 ))" ]; do
			grep -qa "$marker" "$log" 2>/dev/null && break
			kill -0 "$spid" 2>/dev/null || break
			sleep 0.1; n=$(( n + 1 ))
		done
	else
		sleep "$fallback"
	fi
	stop_started_engines
	wait "$spid" 2>/dev/null
	sed 's/\r//' "$log"
	rm -f "$log"
}

run_engine() {
	local marker=$1 ceiling=$2 fallback=$3 input=$4; shift 4
	local log out
	log=$(mktemp)
	local runner="./run-game.sh"
	[ -n "$DEDICATED" ] && runner="./run-server.sh"
	(
		if [ -n "$SCRIPT_FLUSH" ]; then
			n=0
			while [ "$n" -lt "$(( ceiling * 10 ))" ]; do
				grep -qa "$marker" "$log" 2>/dev/null && break
				sleep 0.1; n=$(( n + 1 ))
			done
		else
			sleep "$fallback"
		fi
		printf '%s' "$input"; sleep 3
	) | timeout $(( ceiling + 20 )) script $SCRIPT_FLUSH -qec "$runner $*" "$log" >/dev/null 2>&1
	out=$(sed 's/\r//' "$log")
	rm -f "$log"
	printf '%s\n' "$out"
}

if [ -n "$DEDICATED" ]; then
	OUT=$(run_engine "Kingpin Initialized" 60 6 $'version\nquit\n' +map kpdm1)
else
	OUT=$(run_engine "Kingpin Initialized" 60 6 $'version\nquit\n' +set dedicated 1 +map kpdm1)
fi
if printf '%s' "$OUT" | grep -q "Kingpin Initialized"; then ok "engine starts"; else
	printf '%s\n' "$OUT" | tail -20; die "engine failed to start"
fi
printf '%s' "$OUT" | grep -q "Loading gamei386.so" && ok "game library loads"
printf '%s' "$OUT" | grep -q "packfile" && ok "game data found"
V=$(printf '%s' "$OUT" | grep -oE '"version" is "[^"]*"' | head -1)
[ -n "$V" ] && ok "$V"

# The player may have the game open: stop only engines started here.
stop_started_engines() {
	local pid
	for pid in $(pgrep -x kingpin.x86 2>/dev/null); do
		case "$PRE_PIDS" in
			*" $pid "*) ;;
			*) kill "$pid" 2>/dev/null ;;
		esac
	done
}

if [ -z "$DEDICATED" ] && { [ -n "${DISPLAY:-}" ] || [ -n "${WAYLAND_DISPLAY:-}" ]; }; then
	PRE_PIDS=" $(pgrep -x kingpin.x86 2>/dev/null | tr '\n' ' ')"
	printf '  %sopening the game for a few seconds to check the renderer - it closes itself%s\n' \
		"$C_DIM" "$C_OFF"
	export KP_FULLSCREEN=0
	# Printed after the GL strings, so it means the renderer came up.
	CLIENT_OUT=$(run_client "Kingpin Initialized" 60 3)
	unset KP_FULLSCREEN
	stop_started_engines

	if printf '%s' "$CLIENT_OUT" | grep -q "GL_RENDERER"; then
		ok "renderer: $(printf '%s' "$CLIENT_OUT" | grep -a GL_RENDERER | head -1 | cut -d: -f2- | cut -c1-52)"
	else
		CLOG=$(mktemp); printf '%s\n' "$CLIENT_OUT" > "$CLOG"
		if printf '%s' "$CLIENT_OUT" | grep -q "not owned by root"; then
			echo "   renderer refused to load (ownership check) - log: $CLOG" >&2
		elif printf '%s' "$CLIENT_OUT" | grep -q "Hardware Device not found"; then
			echo "   no usable OpenGL - check the 32-bit Mesa packages - log: $CLOG" >&2
		else
			echo "   could not confirm the renderer started - log: $CLOG" >&2
			echo "   (if you closed the test window yourself, this check proves nothing)" >&2
		fi
	fi
elif [ -n "$DEDICATED" ]; then
	ok "server only - no renderer to check"
else
	ok "no display - skipped the graphical check"
fi

printf '\n%s%s Kingpin is installed.%s\n' "$C_B" "$G_OK" "$C_OFF"
if [ -n "$DEDICATED" ]; then
	printf '  %s%s/run-server.sh +exec server.cfg%s\n' "$C_ACC" "$DST" "$C_OFF"
	printf '  %smain/server.cfg is your game copy'"'"'s own; master.kingpin.info is the live master.%s\n' \
		"$C_DIM" "$C_OFF"
else
	printf '  %s%s/run-game.sh%s\n' "$C_ACC" "$DST" "$C_OFF"
	if [ "$WANT_DESKTOP" = 1 ]; then
		printf '  %sor from your applications menu%s\n' "$C_DIM" "$C_OFF"
	fi
	printf '  %s%s/run-server.sh%s %sto host a game from this same install%s\n' \
		"$C_ACC" "$DST" "$C_OFF" "$C_DIM" "$C_OFF"
fi

# Repeated on purpose: this is the screen read before starting the game.
if [ -n "$MISSING_SOUND" ]; then
	printf '\n'
	warn "there will be no sound until $MISSING_SOUND is installed"
	lib32_hint "$MISSING_SOUND"
fi

if [ -n "$INTERACTIVE" ] && [ -z "$DEDICATED" ]; then
	printf '\n%sStart Kingpin now?%s [Y/n] ' "$C_B" "$C_OFF"
	read -r reply
	case "$reply" in
		[Nn]*) ;;
		*)
			# Not exec: the game would own this terminal and go down with it.
			cd "$DST" || die "cannot enter $DST"
			# nohup too: the terminal can close before setsid has made the new session.
			if command -v setsid >/dev/null 2>&1; then
				setsid nohup ./run-game.sh </dev/null >/dev/null 2>&1 &
			else
				nohup ./run-game.sh </dev/null >/dev/null 2>&1 &
			fi
			# Exiting before setsid has moved the game out of our session takes it down.
			mysid=$(ps -o sid= -p $$ | tr -d ' ')
			for _ in $(seq 1 100); do
				for pid in $(pgrep -x kingpin.x86 2>/dev/null); do
					# PRE_PIDS is only set when the renderer check ran, and set -u is on.
					case " ${PRE_PIDS:-} " in
						*" $pid "*) continue ;;
					esac
					[ "$(ps -o sid= -p "$pid" 2>/dev/null | tr -d ' ')" != "$mysid" ] && break 2
				done
				sleep 0.1
			done
			printf '  %sstarted - closing this window will not stop it%s\n' "$C_DIM" "$C_OFF"
			;;
	esac
fi
