/* LK passes its own 4.14 DTB: point x0 at ours and jump to the Image (offsets patched by mkbootimg.py) */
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
