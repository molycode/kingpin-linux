#!/usr/bin/env python3
"""
kp-patch - apply our documented patches to the pristine 1999 Kingpin Linux binaries.

  kp-patch.py <kingpin.x86> -o <output>
  kp-patch.py --target renderer <ref_glx.so or ref_gl.so> -o <output>
  kp-patch.py --list
"""
import argparse
import hashlib
import struct
import sys

# The pristine 1999 Xatrix Linux binaries, as shipped in the LIFLG kingpin_1.20.tar.
PRISTINE_SHA256 = {
	"engine": {
		"24243179539b97bc58723b23d6443a96878cec791cf040acddb7b9431f9c8d6d": "kingpin.x86",
	},
	"renderer": {
		"6a31f6e0ad218ef76afc717b97a4a6b44ff15a8e3d3170d2ce92ade12935af82": "ref_glx.so",
		"7f6ffdafb4fe41bbde0022b68401662543db4f401e6fcd010569ecc1f0092100": "ref_gl.so",
	},
}

VA_BIAS = 0x08048000


class Patch:
	def __init__(self, name, anchor, delta, old, new, why):
		self.name = name
		self.anchor = anchor
		self.delta = delta        # offset of the edit within the anchor
		self.old = old
		self.new = new
		self.why = why


ENGINE_PATCHES = [
	Patch(
		"nocd",
		bytes.fromhex("833dc09b0b08000f85"), 6,
		bytes.fromhex("00"), bytes.fromhex("01"),
		"cmpl $0x0,0x80b9bc0 -> $0x1, so the following jne always jumps over a "
		"setmntent/getmntent scan of /etc/mtab for an iso9660 mount "
		'("Can\'t read mount table to determine mounted cd location.")',
	),
	Patch(
		# movl $0x3,-0xc(%ebp); jmp +0x18 over the assert block, rejoining at the return.
		"boxfix",
		bytes.fromhex("837df400752168286a0b08"), 6,
		bytes.fromhex("68286a0b0868af0100"),
		bytes.fromhex("c745f403000000eb18"),
		"BoxOnPlaneSide hit an x87 float edge case where neither side bit was set and "
		"tripped assert(sides != 0) at q_shared.c:431. Return 3 (straddling) - the "
		"conservative answer - instead of asserting or returning an invalid 0.",
	),
	Patch(
		# fld 220.0; fmul [esp+0x114] (width/640) -> [esp+0x110] (height/480)
		"preview",
		bytes.fromhex("d9059c300b08d88c24"), 9,
		bytes.fromhex("14"), bytes.fromhex("10"),
		"The player setup preview sizes its viewport 220*(width/640) by "
		"350*(height/480), so the box takes the display's aspect rather than the 220:350 "
		"it was framed for, while fov_x stays a fixed 40 degrees. On 16:9 that drops the "
		"vertical field of view from 60 to 47 degrees: the character is drawn a third too "
		"large and clipped through the head. Taking the width from the height as well "
		"keeps the box at its designed aspect on any display, and changes nothing at 4:3.",
	),
	Patch(
		# 40.0 -> 48.0 in fov_x and in the CalcFov push 29 bytes on; the two must move together.
		"previewfov",
		bytes.fromhex("c78424f0080000"), 7,
		bytes.fromhex("00002042db44244cd95c2440ff742440db44244cd95c2444ff7424446800002042"),
		bytes.fromhex("00004042db44244cd95c2440ff742440db44244cd95c2444ff7424446800004042"),
		"The preview is framed for a 640x480 screen, where the menu is a large part of "
		"the picture. The menu font is a fixed 8 pixels, so the taller the display, the "
		"smaller the text and the further the NAME row drifts down into the model's head "
		"- they meet at 2880x1620. Widening the preview camera from 40 to 48 degrees "
		"draws the model 18% smaller inside the same box, which clears the menu at every "
		"resolution and cannot clip anything at 4:3.",
	),
	Patch(
		# 2*width/3 -> 8*height/9 at equal length; the same number at every 4:3 mode.
		"leader",
		bytes.fromhex("8b0dc43b0c0901c9b856555555f7e989d3c1f91f29cb53"), 0,
		bytes.fromhex("8b0dc43b0c0901c9b856555555f7e989d3c1f91f29cb53"),
		bytes.fromhex("8b0dc83b0c098d0ccd00000000b8398ee338f7e9d1fa52"),
		"The F1 scoreboard sizes the leader's model box from the screen width, so on a "
		"16:9 display the box is taller than the screen and the model is cut off through "
		"the head and the feet - the same defect as the player setup preview, one screen "
		"further on. Taking the size from the height keeps the 4:3 proportions, which is "
		"what the screen was laid out for.",
	),
	Patch(
		# fld 320.0; fmul [esp+0x4c] (width/640) -> [esp+0x48] (height/480)
		"inventory",
		bytes.fromhex("d90574310b08d84c24"), 9,
		bytes.fromhex("4c"), bytes.fromhex("48"),
		"The inventory screen has its own copy of the same box, and the same fixed 40 "
		"degree fov_x, so the player's model is cut off there too on a widescreen "
		"display. 320*(height/480) is the same width at 4:3 and keeps the aspect "
		"everywhere else.",
	),
	Patch(
		# 3*height/4 into [esp+0x48] in integers; eax is dead here and the x87 stack untouched.
		"chat",
		bytes.fromhex("d905180d0b08"), 0,
		bytes.fromhex("d905180d0b08d8c9d97c245c8b4c245cb50c894c2454d96c2454db5c2448d96c245c"),
		bytes.fromhex("a1c83b0c098d0440c1f80289442448") + b"\x90" * 19,
		"Con_DrawNotify anchors the chat block at 360 * (width/640). 360 is a Y "
		"coordinate in 640x480 space, so scaling it by the WIDTH is wrong wherever "
		"the aspect is not 4:3 - and since 360/640 is exactly 9/16, at any 16:9 mode "
		"it evaluates to viddef.height and the chat is pinned to the bottom edge, "
		"under the HUD. At 21:9 it lands off-screen entirely. The HUD it should sit "
		"above uses height/480 (hnum draws at 448*yscale), so this simply adopts the "
		"same convention. Bit-identical at every 4:3 mode in the table.",
	),
	Patch(
		# cmp byte [cls.downloadname],0; jne past the throttle; empty falls through to the stock test.
		"dlgate",
		bytes.fromhex("833dbc167e0800" "7409" "833dd0177e0800" "7516"), 0,
		bytes.fromhex("833dbc167e0800" "7409" "833dd0177e0800" "7516"),
		bytes.fromhex("803d40177e0800" "751f") + b"\x90" * 9,
		"CL_Frame throttles the client to one frame per 100 ms while connecting, and "
		"the download exemption misses the gap between requesting a file and receiving "
		"its first block - so a cold connect spends 100 ms per file doing nothing. "
		"Keying the exemption on cls.downloadname rather than on an open FILE* closes "
		"the gap and leaves the throttle in place for the connect handshake. Measured "
		"on a 185-file map: 46.7s to 29.7s.",
	),
]

RENDERER_PATCHES = [
	Patch(
		# jne -> jmp past the block; the anchor skips the &gl_config load, whose GOT offset differs per renderer.
		"cds",
		bytes.fromhex("8b701485f67563"), 5,
		bytes.fromhex("75"), bytes.fromhex("eb"),
		"R_Init calls R_SetMode() before it works out gl_config.allow_cds, so the very "
		"first R_SetMode() reads a zeroed struct and believes CDS is forbidden. "
		"vid_fullscreen->modified is always true at that point (the engine sets it when "
		"it loads a renderer), so every launch ran "
		'Cvar_SetValue("vid_fullscreen", !vid_fullscreen->value) and inverted the '
		"setting - which the clean quit then wrote back to config.cfg, so fullscreen "
		"alternated on and off forever. R_Init prints \"...allowing CDS\" moments "
		"later on any non-3Dlabs card, so treating CDS as allowed here is what the "
		"renderer itself concludes.",
	),
	Patch(
		# fildl frame; fld1; fld1; faddp; fdivp leaves frame/2.0 where fildl did; nothing later reads 0x28(%esp).
		"beamwidth",
		bytes.fromhex("8b421cc1e81f894424288b521c01542428c17c242801db442428"), 0,
		bytes.fromhex("8b421cc1e81f894424288b521c01542428c17c242801db442428"),
		bytes.fromhex("db421cd9e8d9e8dec1def9") + b"\x90" * 15,
		"R_DrawBeam scales its perpendicular by e->frame / 2 with frame an int, so the "
		"division truncates: width 1 gives a radius of 0 and draws nothing, and every "
		"odd width draws as the even width below it. Dividing in floating point makes "
		"each whole width draw at that width. Even widths - all the stock lasers use "
		"4 or 16 - are unchanged.",
	),
	Patch(
		# the qglGetString(GL_EXTENSIONS) call; the log call to drop sits 39 bytes
		# later at the same distance in both renderers - only the GOT offsets in
		# between differ, and not their instruction lengths.
		"gllog",
		bytes.fromhex("68031f00008b00ffd089c1"), 39,
		bytes.fromhex("ffd0"), bytes.fromhex("9090"),
		"R_Init announces the driver on the console through the engine's log "
		"function - refimport slot 6, which formats each message with vsprintf "
		"into a 4096-byte stack buffer. GL_VENDOR, GL_RENDERER and GL_VERSION "
		"are a few dozen bytes, but GL_EXTENSIONS is the driver's entire "
		"extension list: several kilobytes on a modern card, past the 4079 "
		"bytes the format leaves room for, so the vsprintf runs off the end of "
		"the buffer and corrupts the stack before the first frame is drawn. "
		"Replacing the vsprintf with a bounded one would need new code and a "
		"jump out of line to reach it, so the call is simply dropped instead: "
		"the three arguments it takes are absorbed by the add $0x20,%esp that "
		"follows it either way, so the stack is untouched, and the extensions "
		"were already stored in gl_config before the call - only the console "
		"copy is lost.",
	),
]

VERSION_DOUBLE_OLD = bytes.fromhex("683333f33f6833333333")   # push 1.20 (two halves)
VERSION_DOUBLE_NEW = bytes.fromhex("68285cf33f685c8fc2f5")   # push 1.21
# Entries are 16 bytes: {const char *desc; int w; int h; int mode}.
MODE_TABLE_ALL = [(640, 480), (800, 600), (960, 720), (1024, 768),
                  (1152, 864), (1280, 1024), (1600, 1200)]
# The Visuals menu has its own "[W H]" labels apart from the table's; both must change.
MODE_ENTRIES = {
	5: ((1280, 1024), b"Mode 8: 1280x1024", b"[1280 1024]"),
	6: ((1600, 1200), b"Mode 9: 1600x1200", b"[1600 1200]"),
}

# fld [0x80ada5c] (90.0); fcomp 0x70(%eax) (the player's fov)
GUN_FOV_ANCHOR = bytes.fromhex("d9055cda0a08d85870")
GUN_FOV_STOCK = 90.0

VERSION_INT_SITES = [
	(bytes.fromhex("6a026a78"), 3),
	(bytes.fromhex("6a78685d4f0b08"), 1),
]


def patch_gun_fov(buf, fov):
	"""Raise the fov above which CL_AddViewWeapon stops drawing the view weapon."""
	import struct as _s

	hits = find_unique(buf, GUN_FOV_ANCHOR, "the view weapon fov check")
	if len(hits) != 1:
		sys.exit("error: the view weapon fov check is ambiguous (%d matches)" % len(hits))
	off = _s.unpack("<I", bytes(buf[hits[0] + 2:hits[0] + 6]))[0] - VA_BIAS
	found = _s.unpack("<f", bytes(buf[off:off + 4]))[0]
	if found != GUN_FOV_STOCK:
		sys.exit("error: view weapon fov threshold at 0x%x is %g, not %g"
		         % (off, found, GUN_FOV_STOCK))
	buf[off:off + 4] = _s.pack("<f", float(fov))
	return [(off, 4)]


def find_mode_table(buf):
	import struct as _s

	first = _s.pack("<ii", *MODE_TABLE_ALL[0])
	base = None
	i = 0
	while True:
		j = bytes(buf).find(first, i)
		if j < 0:
			break
		ok = True
		for n, (w, h) in enumerate(MODE_TABLE_ALL):
			off = j + n * 16
			if _s.unpack("<ii", bytes(buf[off:off + 8])) != (w, h):
				ok = False
				break
		if ok:
			base = j
			break
		i = j + 1
	if base is None:
		sys.exit("error: could not locate the video mode table")
	return base


def patch_mode_entry(buf, base, index, width, height):
	"""Repoint video mode `index` at `width`x`height`, both label lists included."""
	import struct as _s

	stock, label, menu = MODE_ENTRIES[index]
	off = base + index * 16
	if _s.unpack("<ii", bytes(buf[off:off + 8])) != stock:
		sys.exit("error: mode entry %d is not %dx%d" % ((index,) + stock))
	buf[off:off + 8] = _s.pack("<ii", width, height)
	edits = [(off, 8)]

	lj = bytes(buf).find(label)
	if lj < 0:
		sys.exit("error: could not locate the mode label '%s'" % label.decode())
	new = label.split(b":")[0] + b": %dx%d" % (width, height)
	if len(new) > len(label):
		sys.exit("error: label '%s' does not fit" % new.decode())
	buf[lj:lj + len(label)] = new + b" " * (len(label) - len(new))
	edits.append((lj, len(label)))

	mj = bytes(buf).find(menu)
	if mj < 0:
		sys.exit("error: could not locate the menu label '%s'" % menu.decode())
	inner = b"%d %d" % (width, height)
	if len(inner) > len(menu) - 2:
		sys.exit("error: menu label '[%s]' does not fit" % inner.decode())
	buf[mj:mj + len(menu)] = b"[" + inner + b" " * (len(menu) - 2 - len(inner)) + b"]"
	edits.append((mj, len(menu)))
	return edits


def find_unique(buf, pattern, what):
	hits = []
	i = 0
	while True:
		j = buf.find(pattern, i)
		if j < 0:
			break
		hits.append(j)
		i = j + 1
	if not hits:
		sys.exit(f"error: could not locate {what} (pattern {pattern.hex()}) - "
		         "is this the pristine 1999 kingpin.x86?")
	return hits


def apply_patch(buf, p):
	hits = find_unique(buf, p.anchor, p.name)
	if len(hits) != 1:
		sys.exit(f"error: {p.name} anchor is ambiguous ({len(hits)} matches)")
	off = hits[0] + p.delta
	found = bytes(buf[off:off + len(p.old)])
	if found != p.old:
		sys.exit(f"error: {p.name} at 0x{off:x}: expected {p.old.hex()}, found {found.hex()}")
	buf[off:off + len(p.new)] = p.new
	return [(off, len(p.new))]


CHAT_STEP_OLD = [
	(bytes.fromhex("dd05ec0c0b08d8c9d97c245c8b44245cb40c89442454d96c2454db5c2410d96c245c"), "block height"),
	(bytes.fromhex("dd05ec0c0b08d8cad97c245c8b4c245cb50c894c2454d96c2454db5c2410d96c245c"), "line step, measuring pass"),
	(bytes.fromhex("dd05ec0c0b08d8c9d97c245c8b4c245cb50c894c2454d96c2454db5c2410d96c245c"), "line step, draw pass"),
]
# floor(3*height/160) by reciprocal multiply into [esp+0x10], exact for any screen size
CHAT_STEP_NEW = bytes.fromhex("a1c83b0c098d0440ba34333333f7e2c1ea0589542410") + b"\x90" * 12

CHAT_GLYPH_OLD = bytes.fromhex("83ec04d91c24d9c1dd05080d0b08d8c9d95c2454d944245483ec04d91c24")
# glyph scale 2v with v = (height/3.0) * 1/640 left in st0; no 1/480 in this binary is addressable
CHAT_GLYPH_NEW = bytes.fromhex("50d91c24db05c83b0c09d83528080b08d80dd40c0b08d9c0d8c050d91c24")
# 6.0 * width/640 == 24.0 * v, and 24.0 is already in .rodata as the soft-wrap column count
CHAT_ADVANCE_ANCHOR = bytes.fromhex("68b8850b0831c98b442438dd05100d0b08")
CHAT_ADVANCE_DELTA = 11
CHAT_ADVANCE_OLD = bytes.fromhex("dd05100d0b08")
CHAT_ADVANCE_NEW = bytes.fromhex("dd05dc0c0b08")


def apply_chat_size(buf):
	"""Make the chat block's glyph size, letter spacing and line step follow the height."""
	edits = []
	for old, what in CHAT_STEP_OLD:
		hits = find_unique(buf, old, f"chat {what}")
		if len(hits) != 1:
			sys.exit(f"error: chat {what} anchor is ambiguous ({len(hits)} matches)")
		off = hits[0]
		buf[off:off + len(CHAT_STEP_NEW)] = CHAT_STEP_NEW
		edits.append((off, len(CHAT_STEP_NEW)))
	hits = find_unique(buf, CHAT_GLYPH_OLD, "chat glyph scale")
	if len(hits) != 1:
		sys.exit(f"error: chat glyph scale anchor is ambiguous ({len(hits)} matches)")
	off = hits[0]
	buf[off:off + len(CHAT_GLYPH_NEW)] = CHAT_GLYPH_NEW
	edits.append((off, len(CHAT_GLYPH_NEW)))
	hits = find_unique(buf, CHAT_ADVANCE_ANCHOR, "chat glyph advance")
	if len(hits) != 1:
		sys.exit(f"error: chat glyph advance anchor is ambiguous ({len(hits)} matches)")
	off = hits[0] + CHAT_ADVANCE_DELTA
	if bytes(buf[off:off + len(CHAT_ADVANCE_OLD)]) != CHAT_ADVANCE_OLD:
		sys.exit(f"error: chat glyph advance at 0x{off:x} is not the expected constant load")
	buf[off:off + len(CHAT_ADVANCE_NEW)] = CHAT_ADVANCE_NEW
	edits.append((off, len(CHAT_ADVANCE_NEW)))
	return edits


# 7 is all MAX_STRINGCMDS (8) lets a packet carry; frames that carry the reliable "download" request no block.
DL_BATCH_HEAD = bytes.fromhex("e879400000" "89c7" "85ff" "0f8cc7000000")
DL_BATCH_TAIL = bytes.fromhex("8b15d4177e08" "a168057e08" "83c424" "8904ba" "e9ed010000")
# 	sub    $0x200,%esp                      scratch for the message and the call args
# 	xor    %ebp,%ebp                        message length
# 	xor    %esi,%esi                        commands written
# 1:	call   0x805dc40                        chooser: block, or <0 for none
# 	test   %eax,%eax ; js 2f
# 	mov    0x87e17d4,%edx                   reqtime[]
# 	mov    0x87e0568,%ecx                   cls.realtime
# 	mov    %ecx,(%edx,%eax,4)               mark it, or the chooser returns it again
# 	movb   $0x04,0x10(%esp,%ebp,1)          clc_stringcmd
# 	inc    %ebp
# 	lea    0x10(%esp,%ebp,1),%edx
# 	mov    %edx,(%esp) ; movl $0x80ae394,0x4(%esp) ; mov %eax,0x8(%esp)
# 	call   0x8049924                        sprintf(p, "nextdl2 %i", block)
# 	add    %eax,%ebp
# 	movb   $0xff,0x10(%esp,%ebp,1)          end of string, as the stock path writes it
# 	inc    %ebp ; inc %esi ; cmp $7,%esi ; jl 1b
# 2:	test   %esi,%esi ; je 3f
# 	lea    0x10(%esp),%edx
# 	mov    %edx,0x8(%esp) ; mov %ebp,0x4(%esp) ; movl $0x87e0600,(%esp)
# 	call   0x8093b44                        Netchan_Transmit
# 	add    $0x200,%esp ; jmp 0x8059e84      CL_SendCmd's epilogue
# 3:	add    $0x200,%esp ; jmp 0x8059c98      stock idle path, keepalive included
DL_BATCH_NEW = bytes.fromhex(
	"81ec0002000031ed31f6e86f40000085c0783b8b15d4177e088b0d68057e0889"
	"0c82c6442c1004458d542c10891424c744240494e30a0889442408e822fdfeff"
	"01c5c6442c10ff454683fe077cbc85f674238d54241089542408896c2404c704"
	"2400067e08e8189f030081c400020000e94d02000081c400020000e956000000"
)


def apply_dl_batch(buf):
	"""Ask for several download blocks per frame instead of one."""
	head = find_unique(buf, DL_BATCH_HEAD, "the download request")
	if len(head) != 1:
		sys.exit("error: the download request is ambiguous (%d matches)" % len(head))
	tail = find_unique(buf, DL_BATCH_TAIL, "the end of the download request")
	if len(tail) != 1:
		sys.exit("error: the end of the download request is ambiguous (%d matches)" % len(tail))
	off = head[0]
	end = tail[0] + len(DL_BATCH_TAIL)
	if end <= off or end - off < len(DL_BATCH_NEW):
		sys.exit("error: the download request is 0x%x bytes, too small for the replacement"
		         % (end - off))
	buf[off:end] = DL_BATCH_NEW + b"\x90" * (end - off - len(DL_BATCH_NEW))
	return [(off, end - off)]


NOTE_TOKEN_VA = 0x090c6840
NOTE_BUF_SIZE = 0x200
# cmp $0xff,-0x8(%ebp); jg over the store - identical at both sites up to the tail each anchor carries.
NOTE_CAP_SITES = [
	(bytes.fromhex("817df8ff0000007f118b45f8ba40680c098a4dfc880c10ff45f8eba5"), "quoted"),
	(bytes.fromhex("817df8ff0000007f118b45f8ba40680c098a4dfc880c10ff45f8ff45f4"), "bare"),
]
NOTE_CAP_DELTA = 3			# the immediate byte within the anchor
NOTE_CAP_CLAMPED = 0x7f		# 128 chars - what com_token provably holds
NOTE_PARSER_HEAD = bytes.fromhex("5589e583ec0c")
NOTE_QUOTED_TO_HEAD = 0xec	# the quoted cap site sits this far into the function
NOTE_PARSER_LEN = 0x16a


def find_notepad_parser(buf):
	"""File bounds of the picnote clue parser - the 256-cap copy of COM_Parse."""
	hits = find_unique(buf, NOTE_CAP_SITES[0][0], "the notepad clue parser")
	if len(hits) != 1:
		sys.exit("error: the notepad clue parser is ambiguous (%d matches)" % len(hits))
	start = hits[0] - NOTE_QUOTED_TO_HEAD
	end = start + NOTE_PARSER_LEN
	# Both COM_Parse copies share this prologue; only the cap site tells them apart.
	if bytes(buf[start:start + len(NOTE_PARSER_HEAD)]) != NOTE_PARSER_HEAD:
		sys.exit("error: no function prologue 0x%x before the notepad cap site" % NOTE_QUOTED_TO_HEAD)
	if bytes(buf[end - 2:end]) != bytes.fromhex("c9c3"):
		sys.exit("error: the notepad clue parser does not end in leave; ret")
	return start, end


def extend_bss(buf, size):
	"""Hand back `size` bytes of .bss past everything the 1999 linker placed."""
	e_phoff = struct.unpack_from("<I", buf, 0x1c)[0]
	e_phentsize, e_phnum = struct.unpack_from("<HH", buf, 0x2a)
	for i in range(e_phnum):
		off = e_phoff + i * e_phentsize
		p_type, _, p_vaddr, _, _, p_memsz, p_flags, _ = struct.unpack_from("<8I", buf, off)
		if p_type == 1 and p_flags & 0x2:
			break
	else:
		sys.exit("error: no writable PT_LOAD to take .bss space from")
	va = p_vaddr + p_memsz
	# Only the last page's slack is safe: already mapped, and brk starts on the next page.
	if va + size > (va + 0xfff) & ~0xfff:
		sys.exit("error: only %d bytes of slack in the last .bss page, need %d"
		         % (((va + 0xfff) & ~0xfff) - va, size))
	struct.pack_into("<I", buf, off + 20, p_memsz + size)
	edits = [(off + 20, 4)]
	e_shoff = struct.unpack_from("<I", buf, 0x20)[0]
	e_shentsize, e_shnum = struct.unpack_from("<HH", buf, 0x2e)
	for i in range(e_shnum):
		sh = e_shoff + i * e_shentsize
		sh_type, _, sh_addr, _, sh_size = struct.unpack_from("<5I", buf, sh + 4)
		if sh_type == 8 and sh_addr + sh_size == va:		# SHT_NOBITS ending where we start
			struct.pack_into("<I", buf, sh + 20, sh_size + size)
			edits.append((sh + 20, 4))
			break
	else:
		sys.exit("error: no .bss section ending at 0x%x to grow" % va)
	return va, edits


def apply_notepad(buf, mode):
	"""Stop a long notepad clue running off the end of com_token."""
	start, end = find_notepad_parser(buf)
	edits = []
	if mode == "clamp":
		for anchor, what in NOTE_CAP_SITES:
			hits = find_unique(buf, anchor, "the %s notepad cap" % what)
			if len(hits) != 1:
				sys.exit("error: the %s notepad cap is ambiguous (%d matches)" % (what, len(hits)))
			off = hits[0] + NOTE_CAP_DELTA
			if buf[off] != 0xff:
				sys.exit("error: notepad cap at 0x%x: expected 0xff, found 0x%02x" % (off, buf[off]))
			buf[off] = NOTE_CAP_CLAMPED
			edits.append((off, 1))
		return edits
	va, edits = extend_bss(buf, NOTE_BUF_SIZE)
	old = struct.pack("<I", NOTE_TOKEN_VA)
	new = struct.pack("<I", va)
	i = start
	while True:
		j = buf.find(old, i, end)
		if j < 0:
			break
		# Real references follow mov $imm,%eax/%edx or movb $imm,abs; anything else is a lookalike.
		if buf[j - 1] not in (0xba, 0xb8) and bytes(buf[j - 2:j]) != bytes.fromhex("c605"):
			sys.exit("error: com_token reference at 0x%x is not a mov immediate" % j)
		buf[j:j + 4] = new
		edits.append((j, 4))
		i = j + 4
	if len(edits) != 9:		# the two header edits plus all seven references
		sys.exit("error: expected 7 com_token references in the notepad parser, found %d"
		         % (len(edits) - 2))
	return edits


VER_MARK_LEVEL = 1
# Unclaimed alignment padding between .rel.plt and .init, already mapped read-only.
VER_MARK_VA = 0x08049398
VER_MARK_OFF = 0x1398
VER_MARK_ROOM = 8
# push "%i"; call va; add esp,8; push eax; push "ver"  - the Cvar_Get that publishes it
VER_MARK_ANCHOR = bytes.fromhex("68edec0a08" "e8b59e0400" "83c408" "50" "68f0ec0a08")
VER_MARK_DELTA = 1
VER_MARK_OLD = bytes.fromhex("edec0a08")		# "%i"


def apply_ver_mark(buf, level):
	"""Announce this engine in userinfo "ver" as <version>m<level>, e.g. 121m1."""
	fmt = ("%%im%d" % level).encode() + b"\x00"
	if len(fmt) > VER_MARK_ROOM:
		sys.exit("error: ver mark %r does not fit the %d spare bytes" % (fmt, VER_MARK_ROOM))
	if bytes(buf[VER_MARK_OFF:VER_MARK_OFF + VER_MARK_ROOM]) != b"\x00" * VER_MARK_ROOM:
		sys.exit("error: the padding at 0x%x is not free" % VER_MARK_VA)
	hits = find_unique(buf, VER_MARK_ANCHOR, "the ver cvar")
	if len(hits) != 1:
		sys.exit("error: the ver cvar is ambiguous (%d matches)" % len(hits))
	off = hits[0] + VER_MARK_DELTA
	found = bytes(buf[off:off + 4])
	if found != VER_MARK_OLD:
		sys.exit("error: ver format at 0x%x: expected %s, found %s"
		         % (off, VER_MARK_OLD.hex(), found.hex()))
	buf[VER_MARK_OFF:VER_MARK_OFF + len(fmt)] = fmt
	buf[off:off + 4] = struct.pack("<I", VER_MARK_VA)
	return [(VER_MARK_OFF, len(fmt)), (off, 4)]


def apply_version(buf):
	edits = []
	hits = find_unique(buf, VERSION_DOUBLE_OLD, "version double")
	for off in hits:
		buf[off:off + len(VERSION_DOUBLE_NEW)] = VERSION_DOUBLE_NEW
		edits.append((off, len(VERSION_DOUBLE_NEW)))
	for pattern, delta in VERSION_INT_SITES:
		h = find_unique(buf, pattern, "version integer")
		if len(h) != 1:
			sys.exit(f"error: version integer anchor {pattern.hex()} is ambiguous")
		off = h[0] + delta
		if buf[off] != 0x78:
			sys.exit(f"error: version integer at 0x{off:x}: expected 0x78, found 0x{buf[off]:02x}")
		buf[off] = 0x79
		edits.append((off, 1))
	return edits


# strcasecmp matches lowercase-then-strcmp only because kp_strlwr folds A-Z and nothing calls setlocale.
TEX_CASE_SCAN = (bytes.fromhex("5755e8"), bytes.fromhex("83c40885c00f841a010000"))
TEX_CASE_CALLS = {
	"ref_glx.so": (bytes.fromhex("8981ffff"), bytes.fromhex("897fffff")),
	"ref_gl.so": (bytes.fromhex("e981ffff"), bytes.fromhex("d97fffff")),
}


def apply_tex_case(buf):
	head, tail = TEX_CASE_SCAN
	for old, new in TEX_CASE_CALLS.values():
		site = head + old + tail
		if buf.count(site) == 1:
			off = buf.find(site) + len(head)
			buf[off:off + len(new)] = new
			return [(off, len(new))]
	sys.exit("error: could not locate GL_FindImage's strcmp call in the texture scan - "
	         "is this a pristine 1999 ref_glx.so or ref_gl.so?")


# Only the calls go: the caller pops each push later together with its neighbours' arguments.
NO_MODULATE_SLOTS = {
	"ref_glx.so": (bytes.fromhex("00040000"), bytes.fromhex("fc030000")),
	"ref_gl.so": (bytes.fromhex("ec030000"), bytes.fromhex("e8030000")),
}


def no_modulate_sites(enable, disable):
	"""Each call site that passes GL_MODULATE, with how often it occurs."""
	push = bytes.fromhex("6800210000")
	return [
		# mov enable(%ebx),%edi; push; mov (%edi),%edi; mov %edi,0x2c(%esp); mov %edi,%eax; call *%eax
		(bytes.fromhex("8bbb") + enable + push + bytes.fromhex("8b3f" "897c242c" "89f8" "ffd0"), 1),
		# mov disable(%ebx),%eax; push; mov (%eax),%eax; call *%eax
		(bytes.fromhex("8b83") + disable + push + bytes.fromhex("8b00" "ffd0"), 2),
	]


def apply_no_modulate(buf):
	for slots in NO_MODULATE_SLOTS.values():
		sites = no_modulate_sites(*slots)
		if all(buf.count(site) == n for site, n in sites):
			edits = []
			for site, _ in sites:
				i = buf.find(site)
				while i >= 0:
					off = i + len(site) - 2
					buf[off:off + 2] = b"\x90" * 2
					edits.append((off, 2))
					i = buf.find(site, off + 2)
			return edits
	sys.exit("error: could not locate the qglEnable/qglDisable(GL_MODULATE) calls - "
	         "is this a pristine 1999 ref_glx.so or ref_gl.so?")


def main():
	ap = argparse.ArgumentParser(description="Patch a pristine Kingpin Linux engine.")
	ap.add_argument("input", nargs="?", help="pristine kingpin.x86 or ref_glx.so")
	ap.add_argument("-o", "--output", help="where to write the patched binary")
	ap.add_argument("--target", choices=["engine", "renderer"], default="engine",
	                help="which pristine binary is being patched (default engine)")
	ap.add_argument("--version", choices=["1.20", "1.21"], default="1.21",
	                help="version the engine reports (default 1.21, for 1.21 servers)")
	ap.add_argument("--no-boxfix", action="store_true",
	                help="leave the BoxOnPlaneSide assert in place")
	ap.add_argument("--no-nocd", action="store_true", help="leave the CD check in place")
	ap.add_argument("--notepad", choices=["buffer", "clamp", "none"], default="buffer",
	                help="how to stop a long F1 notepad clue overrunning com_token: give "
	                     "the clue parser its own buffer so nothing is truncated (default), "
	                     "clamp its token cap to the 128 chars com_token holds, or leave "
	                     "the 1999 bug in place")
	ap.add_argument("--fullscreen-mode", metavar="WxH",
	                help="repoint the last video mode at this resolution, so the engine "
	                     "can fill a widescreen display (e.g. 2880x1620)")
	ap.add_argument("--gun-fov", metavar="DEGREES", type=int,
	                help="fov above which the view weapon is hidden (stock 90, which a "
	                     "widescreen display always exceeds - pass the fov being seeded)")
	ap.add_argument("--default-mode", metavar="WxH",
	                help="repoint mode index 5 at this resolution, giving the install a "
	                     "windowed default smaller than the display (e.g. 1920x1080)")
	ap.add_argument("--force", action="store_true",
	                help="proceed even if the input is not the known pristine binary")
	ap.add_argument("--list", action="store_true", help="describe the patches and exit")
	args = ap.parse_args()

	if args.list:
		for p in ENGINE_PATCHES + RENDERER_PATCHES:
			print(f"{p.name}:\n  {p.why}\n")
		print("gunfov:\n  CL_AddViewWeapon hides the view weapon whenever the fov is wider\n"
		      "  than 90 degrees, which assumes a 4:3 screen. The Hor+ fov a widescreen\n"
		      "  display needs is above 90 by construction, so the player's own weapon is\n"
		      "  never drawn. Raising the threshold to the fov actually being used keeps the\n"
		      "  check meaningful and is a no-op on a 4:3 display, where the fov stays 90.\n")
		print("chatsize:\n  Con_DrawNotify scales the whole chat block by viddef.width/640.\n  Five of its consumers are vertical - the block height, two line steps, the\n  glyph size and the letter spacing - and at 16:9 they come out a third too\n  large. They are moved onto the height, leaving the two wrap column counts,\n  which are genuinely horizontal, alone. Bit-identical at every 4:3 mode.\n")
		print("dlbatch:\n  CL_SendCmd requests one 1024-byte download block per rendered frame, so a\n  map transfer runs at the frame rate - about 130 KiB/s - however fast the link\n  is. The client already tracks a received bitmap, a per-block request time, a\n  3-second retransmit and a congestion window of rate/800 blocks, so it is only\n  the caller that is serial. kpded2 answers one block per nextdl2 command and\n  runs every command in a packet, so the branch is rewritten to ask seven times\n  per packet - all that MAX_STRINGCMDS allows. No server change, and nothing the\n  server needs to know about the client first. Measured 143 -> 999 blocks/s on a\n  single map, and a 459-file cold connect from 229s to 82s.\n")
		print("notepad:\n  The F1 notepad clue is parsed by a second copy of COM_Parse whose only\n  caller is the picnote layout handler. Its token cap was raised to 256 chars\n  while it kept writing the com_token the real COM_Parse sizes at 128, and 152\n  bytes past that buffer sits a byte-swap function pointer that is called a few\n  instructions later. A clue over 151 chars therefore overwrites a live function\n  pointer with its own text and the engine jumps into the clue - 6 of the game's\n  53 clues do, the 207-char Poisonville opener among them. This is the long-reported\n  \"random crashes in single player with notepad\", and a malicious server can aim\n  it. 'buffer' repoints the parser at 512 bytes taken from the slack in the last\n  .bss page, which no linker ever handed out and the kernel already maps, so the\n  256-char cap becomes honest and no clue is truncated. 'clamp' instead lowers\n  the cap to the 128 chars com_token provably holds, which needs no ELF change\n  but clips 8 clues.\n")
		print("vermark:\n  A server can only send a long notepad clue to a client it knows can take\n  one, and nothing in the stock protocol says so. kpded2 already reads a patch\n  level out of userinfo \"ver\" written as \"121p<N>\", whose digits still atoi() to\n  121 for every game library, so this borrows the shape and writes \"121m<N>\"\n  instead - deliberately not 'p'. Those levels are a capability ladder for\n  another patched client: \"121p1\" alone would make kpded2 drop the workarounds it\n  applies to unpatched clients, and \"121p4\" would switch downloads to a\n  compressed protocol this engine cannot parse. The format string lives in 8\n  bytes of alignment padding between .rel.plt and .init that no section claims.\n  Applied only with --notepad buffer, since only that makes a long clue safe.\n")
		print("texcase:\n  GL_FindImage looks a name up in the loaded-texture cache with strcmp and\n  only lowercases it afterwards, for the load, so every image is cached under\n  its lowercase name and never found again under the spelling the map uses.\n  Every texinfo naming a texture in upper or mixed case loads a fresh copy -\n  sr2 holds 30 of props/box_sr_m6 and 11 of props/box_sr_m5 - and a map heavy\n  in mixed-case names can reach MAX_GLTEXTURES (1024), which drops the player\n  out of the map. Comparing without case makes the lookup agree with the load.\n")
		print("modulate:\n  R_DrawReflectiveSurfaces brackets its work in qglEnable and\n  qglDisable(GL_MODULATE), and R_BlendLightmaps ends in another\n  qglDisable(GL_MODULATE). GL_MODULATE is a texture environment mode, not a\n  capability, so the driver rejects each call as GL_INVALID_ENUM and changes\n  nothing - but a Mesa built with debug enabled prints every one, and\n  R_BlendLightmaps runs every frame. Dropping the calls leaves the GL state\n  exactly as it was.\n")
		print("version:\n  Five sites push the version as an IEEE double and two as a small\n"
		      "  integer. 1.20 and 1.21 are functionally identical engines - verified by\n"
		      "  diffing both the Linux and the Windows builds - so this only affects the\n"
		      "  multiplayer version handshake.\n")
		return 0

	if not args.input or not args.output:
		ap.error("input and -o/--output are required")

	data = open(args.input, "rb").read()
	got = hashlib.sha256(data).hexdigest()
	print(f"input      : {args.input}")
	print(f"sha256     : {got}")
	known = PRISTINE_SHA256[args.target]
	if got in known:
		print(f"identified : pristine 1999 {known[got]}")
	else:
		names = " or ".join(sorted(known.values()))
		expected = "".join(f"\n  expected {h}  ({n})"
		                   for h, n in sorted(known.items(), key=lambda kv: kv[1]))
		msg = f"input is not a known pristine 1999 {names}{expected}"
		if not args.force:
			sys.exit(f"error: {msg}\n  (use --force to override; patches still verify their own bytes)")
		print(f"warning: {msg}")

	buf = bytearray(data)
	applied = []
	for p in (ENGINE_PATCHES if args.target == "engine" else RENDERER_PATCHES):
		if (p.name == "boxfix" and args.no_boxfix) or (p.name == "nocd" and args.no_nocd):
			print(f"skipped    : {p.name}")
			continue
		edits = apply_patch(buf, p)
		applied.append((p.name, edits))
	modes = [(flag, spec, index) for flag, spec, index in
	         (("--fullscreen-mode", args.fullscreen_mode, 6),
	          ("--default-mode", args.default_mode, 5)) if spec]
	if modes and args.target != "engine":
		ap.error("%s only applies to --target engine" % modes[0][0])
	if modes:
		base = find_mode_table(buf)
		for flag, spec, index in modes:
			try:
				w, h = (int(v) for v in spec.lower().split("x"))
			except ValueError:
				sys.exit("error: %s wants WxH, e.g. 1920x1080" % flag)
			applied.append(("mode%d" % index, patch_mode_entry(buf, base, index, w, h)))

	if args.target == "renderer":
		applied.append(("texcase", apply_tex_case(buf)))
		applied.append(("modulate", apply_no_modulate(buf)))

	if args.target == "engine":
		applied.append(("chatsize", apply_chat_size(buf)))
		applied.append(("dlbatch", apply_dl_batch(buf)))
		if args.notepad == "none":
			print("skipped    : notepad (clue overflow left in place)")
		else:
			applied.append(("notepad", apply_notepad(buf, args.notepad)))
		# Only the relocated buffer makes a long clue safe, so only it earns the mark.
		if args.notepad == "buffer":
			applied.append(("vermark", apply_ver_mark(buf, VER_MARK_LEVEL)))

	if args.gun_fov is not None:
		if args.target != "engine":
			ap.error("--gun-fov only applies to --target engine")
		if not 1 <= args.gun_fov <= 179:
			sys.exit("error: --gun-fov wants degrees in 1..179")
		applied.append(("gunfov", patch_gun_fov(buf, args.gun_fov)))

	if args.target == "engine":
		if args.version == "1.21":
			applied.append(("version", apply_version(buf)))
		else:
			print("skipped    : version (engine will report 1.20)")

	if len(buf) != len(data):
		sys.exit("internal error: output size changed")

	with open(args.output, "wb") as f:
		f.write(buf)

	changed = sum(1 for a, b in zip(data, buf) if a != b)
	print(f"output     : {args.output}")
	print(f"sha256     : {hashlib.sha256(bytes(buf)).hexdigest()}")
	print(f"bytes changed: {changed}")
	for name, edits in applied:
		locs = " ".join(f"0x{o:x}+{n}" for o, n in edits)
		print(f"  {name:<8} {locs}")
	return 0


if __name__ == "__main__":
	sys.exit(main())
