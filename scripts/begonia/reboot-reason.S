/*
 * reboot-reason: reboot(LINUX_REBOOT_CMD_RESTART2, argv[1]), e.g. "reboot-reason recovery".
 * busybox's reboot can't pass a reason. Static, no libc:
 *   clang --target=aarch64-linux-gnu -nostdlib -static -fuse-ld=lld reboot-reason.S -o reboot-reason
 */
	.text
	.globl	_start
_start:
	ldr	x9, [sp]		/* argc */
	cmp	x9, #2
	b.lt	usage
	ldr	x3, [sp, #16]		/* argv[1] */
	movz	x0, #0xdead
	movk	x0, #0xfee1, lsl #16	/* LINUX_REBOOT_MAGIC1 */
	movz	x1, #0x1969
	movk	x1, #0x2812, lsl #16	/* LINUX_REBOOT_MAGIC2 */
	movz	x2, #0xc3d4
	movk	x2, #0xa1b2, lsl #16	/* LINUX_REBOOT_CMD_RESTART2 */
	mov	x8, #142		/* __NR_reboot */
	svc	#0
	mov	x0, #1
	b	exit
usage:
	mov	x0, #2
exit:
	mov	x8, #93			/* __NR_exit */
	svc	#0
