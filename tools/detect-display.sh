#!/bin/sh
# Print the display resolution to target, as "WIDTHxHEIGHT", or nothing if unknown.
# KP_RESOLUTION=WxH overrides it.
set -u

emit() {
	case "$1" in
		[1-9][0-9]*x[1-9][0-9]*)
			w=${1%x*}; h=${1#*x}
			if [ "$w" -ge 640 ] && [ "$h" -ge 480 ] \
			   && [ "$w" -le 16384 ] && [ "$h" -le 16384 ]; then
				echo "${w}x${h}"
				exit 0
			fi
			;;
	esac
}

[ -n "${KP_RESOLUTION:-}" ] && emit "$KP_RESOLUTION"

if [ -n "${DISPLAY:-}" ] && command -v xrandr >/dev/null 2>&1; then
	emit "$(xrandr --current 2>/dev/null | awk '/\*/{print $1; exit}')"
fi

if [ -n "${WAYLAND_DISPLAY:-}" ]; then
	if command -v wlr-randr >/dev/null 2>&1; then
		emit "$(wlr-randr 2>/dev/null | awk '/current/{print $1; exit}')"
	fi
	if command -v kscreen-doctor >/dev/null 2>&1; then
		emit "$(kscreen-doctor -o 2>/dev/null \
			| grep -oE '[0-9]+x[0-9]+@[0-9.]+\*' | head -1 | cut -d@ -f1)"
	fi
	if command -v swaymsg >/dev/null 2>&1; then
		emit "$(swaymsg -t get_outputs 2>/dev/null \
			| grep -oE '"width": *[0-9]+|"height": *[0-9]+' \
			| head -2 | grep -oE '[0-9]+' | paste -sd x -)"
	fi
fi

# The panel's preferred mode, often not the one the desktop runs, so only as a last resort.
for m in /sys/class/drm/*/modes; do
	[ -s "$m" ] || continue
	status="$(dirname "$m")/status"
	[ -f "$status" ] && [ "$(cat "$status" 2>/dev/null)" = "connected" ] || continue
	emit "$(head -1 "$m")"
done

exit 1
