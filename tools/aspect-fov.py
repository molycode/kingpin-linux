#!/usr/bin/env python3
"""
Work out the field of view a given display aspect ratio needs.

Quake 2 treats `fov` as horizontal and derives vertical from the aspect:

    fov_y = 2 * atan( tan(fov_x / 2) * height / width )

So widening the display at a fixed `fov` does not show more - it crops the top and
bottom. Rescaling so the vertical view matches the 4:3 original turns the extra width
into a genuine gain ("Hor+") instead of a loss.

  aspect-fov.py <width> <height>              -> the fov for that display
  aspect-fov.py <width> <height> <fov>        -> rescale one specific fov
  aspect-fov.py <width> <height> --file <cfg> -> rescale every fov in a config
"""
import math
import re
import sys


def widen(fov_43, width, height):
	"""The horizontal fov that preserves 4:3's vertical view at width:height."""
	vertical = 2 * math.atan(math.tan(math.radians(fov_43) / 2) * 3 / 4)
	return round(math.degrees(2 * math.atan(math.tan(vertical / 2) * width / height)))


def main():
	if len(sys.argv) < 3:
		sys.exit(__doc__.strip())
	try:
		w, h = int(sys.argv[1]), int(sys.argv[2])
	except ValueError:
		sys.exit("width and height must be integers")
	if w <= 0 or h <= 0:
		sys.exit("width and height must be positive")

	rest = sys.argv[3:]
	if rest and rest[0] == "--file":
		if len(rest) < 2:
			sys.exit("--file needs a path")
		path = rest[1]
		try:
			src = open(path).read()
		except OSError as e:
			sys.exit(f"cannot read {path}: {e}")
		out = re.sub(r'(fov\s+")(\d+)(")',
		             lambda m: m.group(1) + str(widen(int(m.group(2)), w, h)) + m.group(3),
		             src)
		if out != src:
			open(path, "w").write(out)
			print("rescaled")
		else:
			print("nothing to rescale")
		return 0

	base = int(rest[0]) if rest else 90
	print(widen(base, w, h))
	return 0


if __name__ == "__main__":
	sys.exit(main())
