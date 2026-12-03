#!/usr/bin/env python3
"""Pack a Redmi Note 8 Pro (begonia) boot.img that Xiaomi's LK will boot with our own DTB.

Xiaomi's begonia LK always starts the kernel with its own 4.14 DTB and ignores any DTB in the boot image.
So the "kernel" LK decompresses is a blob:

    0x000000  dtbswap stub (dtbswap.S): x0 = our DTB, jump to the Image
    0x180000  arm64 Image (LK puts the blob at 0x40080000, so the Image lands at 0x40200000: 2 MiB aligned)
    Image + image_size (incl. BSS), 64 KiB aligned: our DTB

The DTB carries what LK would have filled in: memory and firmware carve-outs (begonia-lk-memory.dtsi),
bootargs (begonia-ms1-chosen.dtsi) and the initrd range, which this script appends (LK loads the ramdisk
at the header's 0x47c80000). The header cmdline only needs bootopt, which LK reads to start a 64-bit kernel.

The ramdisk is this folder's init plus a static busybox (not in the tree; pass it with --busybox).

Needs python3, cpp, clang and llvm-objcopy. Example:
    make O=../out ARCH=arm64 LLVM=1 begonia_ms1_defconfig Image
    scripts/begonia/mkbootimg.py --build ../out --busybox ~/busybox-arm64 -o boot-ms1.img
"""
import argparse, gzip, hashlib, io, os, struct, subprocess, sys, tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
SRC = os.path.normpath(os.path.join(HERE, '..', '..'))
DTSDIR = os.path.join(SRC, 'arch', 'arm64', 'boot', 'dts', 'mediatek')
DTS = os.path.join(DTSDIR, 'mt6785-xiaomi-begonia-ms1.dts')

PAGE = 2048
PART_SIZE = 64 * 1024 * 1024  # boot partition
KERNEL_ADDR = 0x40080000      # where LK puts the decompressed kernel blob
RAMDISK_ADDR = 0x47c80000     # where LK loads the ramdisk
TAGS_ADDR = 0x4bc80000
DTB_ADDR = 0x4bc80000
OS_VERSION = 0x220001a9       # value from the stock boot.img header (LK doesn't check it)
IMAGE_OFF = 0x180000
HDR_CMDLINE = 'bootopt=64S3,32N2,64N2'


def gz(data):  # deterministic gzip (no name, mtime 0)
    bio = io.BytesIO()
    with gzip.GzipFile(fileobj=bio, mode='wb', compresslevel=9, mtime=0, filename='') as g:
        g.write(data)
    return bio.getvalue()


def cpio(ents):
    """newc archive of [name, mode, body, (rdev major, minor)] entries."""
    out = bytearray()
    for ino, (name, mode, body, rdev) in enumerate(ents + [['TRAILER!!!', 0, b'', (0, 0)]], 300001):
        nlink = 2 if mode & 0o040000 else 1
        f = [ino, mode, 0, 0, nlink, 0, len(body), 0, 0, rdev[0], rdev[1], len(name) + 1, 0]
        out += b'070701' + b''.join(b'%08X' % x for x in f) + name.encode() + b'\0'
        out += b'\0' * (-len(out) % 4)
        out += body
        out += b'\0' * (-len(out) % 4)
    return bytes(out)


def busybox_applets(bb):
    """The applet name table (NUL-separated, sorted, starts with "[", "[[") inside the busybox binary.
    busybox --install / --list did nothing in this initramfs, so the links go into the cpio."""
    i = bb.find(b'[\x00[[\x00')
    if i < 0:
        sys.exit('busybox applet table not found (is it a busybox binary?)')
    names = []
    while True:
        k = bb.index(b'\x00', i)
        n = bb[i:k]
        if not n or not all(32 < c < 127 for c in n):
            break
        names.append(n.decode())
        i = k + 1
    return names


def build_ramdisk(busybox):
    init = open(os.path.join(HERE, 'init'), 'rb').read().replace(b'\r\n', b'\n')
    bb = open(busybox, 'rb').read()
    if bb[:4] != b'\x7fELF' or bb[18] != 183:  # EM_AARCH64
        sys.exit('%s is not an arm64 ELF' % busybox)
    ents = [[d, 0o040755, b'', (0, 0)] for d in ('bin', 'dev', 'proc', 'sys', 'tmp', 'mnt', 'config')]
    # A bionic-static busybox aborts in every new process ("getentropy failed") unless getrandom() works or
    # /dev/urandom exists; early in boot neither holds, so the nodes are in the cpio (under devtmpfs later).
    for name, mode, rdev in (('console', 0o020600, (5, 1)), ('null', 0o020666, (1, 3)),
                             ('random', 0o020666, (1, 8)), ('urandom', 0o020666, (1, 9)),
                             ('zero', 0o020666, (1, 5)), ('kmsg', 0o020644, (1, 11)),
                             ('tty0', 0o020620, (4, 0)), ('tty', 0o020666, (5, 0))):
        ents.append(['dev/' + name, mode, b'', rdev])
    ents.append(['bin/busybox', 0o100755, bb, (0, 0)])
    for a in busybox_applets(bb):
        if a not in ('busybox', 'init'):
            ents.append(['bin/' + a, 0o120777, b'busybox', (0, 0)])
    ents.append(['bin/reboot-reason', 0o100755, build_reboot_reason(), (0, 0)])
    ents.append(['init', 0o100755, init, (0, 0)])
    return gz(cpio(ents))


def build_reboot_reason():
    """reboot-reason.S: reboot with a reason ("reboot-reason recovery"), which busybox's reboot can't pass."""
    with tempfile.TemporaryDirectory() as t:
        o = os.path.join(t, 'reboot-reason')
        run(['clang', '--target=aarch64-linux-gnu', '-nostdlib', '-static', '-fuse-ld=lld',
             os.path.join(HERE, 'reboot-reason.S'), '-o', o])
        return open(o, 'rb').read()


def run(cmd):
    subprocess.run(cmd, check=True)


def build_dtb(dtc, rd_size):
    with tempfile.TemporaryDirectory() as t:
        pre = os.path.join(t, 'ms1.dts')
        run(['cpp', '-nostdinc', '-undef', '-D__DTS__', '-x', 'assembler-with-cpp',
             '-I', os.path.join(SRC, 'include'), '-I', DTSDIR,
             '-I', os.path.join(SRC, 'scripts', 'dtc', 'include-prefixes'), '-o', pre, DTS])
        with open(pre, 'a') as f:  # later nodes merge into /chosen
            f.write('\n/ {\n\tchosen {\n\t\tlinux,initrd-start = <0x0 0x%x>;\n'
                    '\t\tlinux,initrd-end = <0x0 0x%x>;\n\t};\n};\n' % (RAMDISK_ADDR, RAMDISK_ADDR + rd_size))
        dtb = os.path.join(t, 'ms1.dtb')
        run([dtc, '-q', '-I', 'dts', '-O', 'dtb', '-o', dtb, pre])
        return open(dtb, 'rb').read()


def build_stub(dtb_off):
    with tempfile.TemporaryDirectory() as t:
        o, b = os.path.join(t, 's.o'), os.path.join(t, 's.bin')
        run(['clang', '--target=aarch64-linux-gnu', '-c', os.path.join(HERE, 'dtbswap.S'), '-o', o])
        run(['llvm-objcopy', '-O', 'binary', '-j', '.text', o, b])
        stub = bytearray(open(b, 'rb').read())
    for marker, val in ((0x4454424f46465345, dtb_off), (0x474d494f46465345, IMAGE_OFF)):
        i = stub.find(struct.pack('<Q', marker))
        assert i > 0 and i % 8 == 0, 'stub placeholder not found'
        stub[i:i + 8] = struct.pack('<Q', val)
    assert len(stub) < IMAGE_OFF
    return bytes(stub)


def boot_img(kernel, ramdisk, dtb):
    """Android boot image header v2, page 2048 (the layout of the stock begonia boot.img)."""
    h = bytearray(1660)
    h[0:8] = b'ANDROID!'
    struct.pack_into('<10I', h, 8, len(kernel), KERNEL_ADDR, len(ramdisk), RAMDISK_ADDR, 0, 0,
                     TAGS_ADDR, PAGE, 2, OS_VERSION)
    h[64:64 + len(HDR_CMDLINE)] = HDR_CMDLINE.encode()
    sha = hashlib.sha1()
    for p in (kernel, ramdisk, b'', b'', dtb):  # kernel, ramdisk, second, recovery_dtbo, dtb
        sha.update(p)
        sha.update(struct.pack('<I', len(p)))
    h[576:596] = sha.digest()
    struct.pack_into('<IQI', h, 1632, 0, 0, len(h))         # recovery_dtbo size/offset, header_size
    struct.pack_into('<IQ', h, 1648, len(dtb), DTB_ADDR)   # dtb size/addr
    out = bytearray()
    for p in (bytes(h), kernel, ramdisk, dtb):
        out += p + b'\0' * (-len(p) % PAGE)
    return bytes(out)


def main():
    ap = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    ap.add_argument('--build', required=True, help='kernel build (O=) directory, with arch/arm64/boot/Image')
    ap.add_argument('--busybox', required=True, help='static arm64 busybox for the initramfs')
    ap.add_argument('-o', '--output', default='boot-ms1.img')
    a = ap.parse_args()

    image = open(os.path.join(a.build, 'arch', 'arm64', 'boot', 'Image'), 'rb').read()
    if image[56:60] != b'ARMd':
        sys.exit('not an arm64 Image')
    text_offset, image_size = struct.unpack_from('<QQ', image, 8)
    assert text_offset == 0

    ramdisk = build_ramdisk(a.busybox)
    dtb = build_dtb(os.path.join(a.build, 'scripts', 'dtc', 'dtc'), len(ramdisk))
    dtb_off = (IMAGE_OFF + image_size + 0xffff) & ~0xffff
    stub = build_stub(dtb_off)

    blob = bytearray(dtb_off + len(dtb))
    blob[0:len(stub)] = stub
    blob[IMAGE_OFF:IMAGE_OFF + len(image)] = image
    blob[dtb_off:] = dtb
    assert KERNEL_ADDR + len(blob) < RAMDISK_ADDR, 'kernel blob overlaps the ramdisk'
    kernel = gz(bytes(blob))

    img = boot_img(kernel, ramdisk, dtb)
    assert len(img) <= PART_SIZE, 'image larger than the boot partition'
    open(a.output, 'wb').write(img)
    print('Image @%#x (image_size %#x), DTB @%#x, ramdisk @%#x-%#x'
          % (KERNEL_ADDR + IMAGE_OFF, image_size, KERNEL_ADDR + dtb_off, RAMDISK_ADDR, RAMDISK_ADDR + len(ramdisk)))
    for n, b in (('kernel blob.gz', kernel), ('ramdisk', ramdisk), ('dtb', dtb), (a.output, img)):
        print('%-15s %9d bytes  sha256 %s' % (n, len(b), hashlib.sha256(b).hexdigest()))


if __name__ == '__main__':
    main()
