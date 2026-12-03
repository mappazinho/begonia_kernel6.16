/*
 * begonia LK -> Linux DTB swap stub.
 *
 * Xiaomi's begonia LK always boots the kernel with its own 4.14 DTB (lk_main_dtb from the lk partition + the
 * dtbo overlay) and ignores any DTB in the boot image. LK decompresses the kernel blob to 0x40080000 and
 * jumps here with the MMU off. We point x0 at our own DTB (appended to the blob) and jump to the real arm64
 * Image, which sits at a 2 MiB-aligned address (blob offset 0x180000 -> 0x40200000).
 *
 * The two 64-bit offsets below are relative to _start and are filled in by mkbootimg.py.
 */
	.text
	.globl	_start
_start:
	adr	x5, _start
	ldr	x0, dtb_off
	add	x0, x5, x0
	mov	x1, xzr
	mov	x2, xzr
	mov	x3, xzr
	ldr	x6, img_off
	add	x6, x5, x6
	br	x6

	.balign	8
dtb_off:
	.quad	0x4454424f46465345	/* placeholder, patched */
img_off:
	.quad	0x474d494f46465345	/* placeholder, patched */
