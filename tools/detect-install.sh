#!/bin/bash
# Find copies of Kingpin that could be used as an install source.
#
#   tools/detect-install.sh
#
# Prints one candidate per line as "<label><TAB><path>", most likely first, and
# nothing at all when there is none.
set -u

seen=""
emit() {
	local label=$1 dir=$2
	[ -d "$dir" ] || return 0
	[ -e "$dir/main/pak0.pak" ] || [ -e "$dir/main/Pak0.pak" ] || return 0
	# Realpath so the same install found twice by different routes prints once.
	local real
	real=$(cd "$dir" && pwd -P) || return 0
	case "$seen" in *"|$real|"*) return 0 ;; esac
	seen="$seen|$real|"
	printf '%s\t%s\n' "$label" "$real"
}

steam_roots() {
	local r
	for r in "$HOME/.steam/steam" "$HOME/.local/share/Steam" \
	         "$HOME/snap/steam/common/.local/share/Steam" \
	         "$HOME/.var/app/com.valvesoftware.Steam/.local/share/Steam"; do
		[ -d "$r" ] && printf '%s\n' "$r"
		if [ -f "$r/steamapps/libraryfolders.vdf" ]; then
			grep -oE '"path"[[:space:]]+"[^"]+"' "$r/steamapps/libraryfolders.vdf" 2>/dev/null \
				| sed -E 's/.*"path"[[:space:]]+"([^"]+)"/\1/'
		fi
	done
}

while IFS= read -r root; do
	emit "Steam" "$root/steamapps/common/Kingpin"
done < <(steam_roots)

for d in "$HOME/GOG Games/Kingpin Life of Crime" "$HOME/GOG Games/Kingpin" \
         "$HOME/Games/Kingpin" "$HOME/Kingpin" "$HOME/kingpin"; do
	emit "GOG or manual" "$d"
done

for prefix in "$HOME/.wine" "$HOME/.local/share/wineprefixes"/* \
              "$HOME/Games"/*/pfx "$HOME/.var/app/*/data/wine"; do
	[ -d "$prefix/drive_c" ] || continue
	for d in "$prefix/drive_c"/*/Kingpin "$prefix/drive_c"/*/*/Kingpin \
	         "$prefix/drive_c/Program Files"/*/Kingpin \
	         "$prefix/drive_c/Program Files (x86)"/*/Kingpin; do
		emit "Wine" "$d"
	done
done
