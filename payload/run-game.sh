#!/bin/bash
# Launch Kingpin natively. The settings a player can change are described in the README;
# KP_FULLSCREEN=1 or 0 forces fullscreen or windowed for one run, KP_DEVELOPER=1 opens the console in play.
cd "$(dirname "$(readlink -f "$0")")" || exit 1

SHIM="$PWD/kp_compat.so"

export LD_LIBRARY_PATH=".:${LD_LIBRARY_PATH}"
export MESA_EXTENSION_MAX_YEAR=2005

# gl_swapinterval cannot do this: ref_glx.so never looks up a GLX swap-control entry point.
if [ "${KP_VSYNC:-0}" != "1" ]; then
	export vblank_mode=0          # Mesa: Intel, AMD, nouveau
	export __GL_SYNC_TO_VBLANK=0  # NVIDIA's proprietary driver
fi
export KP_LATENCY_MS="${KP_LATENCY_MS:-15}"
export PULSE_LATENCY_MSEC="${PULSE_LATENCY_MSEC:-$KP_LATENCY_MS}"

# Not exported: every 64-bit program started here would print an ELF-class error for the shim.
KP_PRELOAD="${LD_PRELOAD:-}"
[ -f "$SHIM" ] && KP_PRELOAD="$SHIM${LD_PRELOAD:+:$LD_PRELOAD}"

# Only settings the menus lack: this file runs after config.cfg, so it would undo a menu choice.
if [ ! -f main/kplaunch.cfg ]; then
	cat > main/kplaunch.cfg <<'CFG'
// Defaults for the settings Kingpin has no menu entry for. Yours to change, and
// nothing overwrites this file. See the README for what each one does.
set s_mixahead 0.15
set m_yaw 0.022
set m_pitch 0.022
set cl_maxfps 125
CFG
fi

# The engine skips its own d1 when given + commands; without it the menus sit on the console.
START="+d1"
# Under a cold +connect the menu d1 raises could never be dismissed.
case " $* " in *dedicated*|*" +connect "*) START="" ;; esac

# sndspeed must be a +set: the sound device opens before kplaunch.cfg runs.
# gl_driver must be named: the engine's own probe never reaches libGL.so and crashes.
LD_PRELOAD="$KP_PRELOAD" exec ./kingpin.x86 \
	+set vid_ref glx \
	+set gl_driver libGL.so \
	+set developer "${KP_DEVELOPER:-0}" \
	+set sndspeed "${KP_SNDSPEED:-22050}" \
	+exec kplaunch.cfg \
	$START \
	"$@"
