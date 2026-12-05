#!/usr/bin/env python3
"""Pack a begonia boot.img: dtbswap stub + Image + our DTB as the kernel blob (LK forces its own DTB)."""
# Blob layout: stub @0, Image @0x180000 (= 0x40200000), DTB after Image + image_size (64 KiB aligned).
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
    """Applet names from busybox's name table (--install/--list do nothing here)."""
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


def firmware_ents(top):
    """cpio entries putting the files under top into /lib/firmware."""
    if not os.path.isdir(top):
        sys.exit('%s is not a directory' % top)
    ents = [[d, 0o040755, b'', (0, 0)] for d in ('lib', 'lib/firmware')]
    for root, dirs, files in os.walk(top):
        dirs.sort()
        rel = os.path.relpath(root, top).replace(os.sep, '/')
        dst = 'lib/firmware' if rel == '.' else 'lib/firmware/' + rel
        if rel != '.':
            ents.append([dst, 0o040755, b'', (0, 0)])
        for f in sorted(files):
            ents.append([dst + '/' + f, 0o100644, open(os.path.join(root, f), 'rb').read(), (0, 0)])
    return ents


def root_ents(top):
    """cpio entries putting the tree under top at the ramdisk root (bin/ dirs executable, symlinks kept)."""
    if not os.path.isdir(top):
        sys.exit('%s is not a directory' % top)
    ents = []
    for root, dirs, files in os.walk(top):
        dirs.sort()
        rel = os.path.relpath(root, top).replace(os.sep, '/')
        if rel != '.':
            ents.append([rel, 0o040755, b'', (0, 0)])
        for f in sorted(files):
            src = os.path.join(root, f)
            dst = f if rel == '.' else rel + '/' + f
            if os.path.islink(src):
                ents.append([dst, 0o120777, os.readlink(src).encode(), (0, 0)])
            else:
                x = '/bin/' in '/' + dst or dst.endswith('linker64') or '/ld-musl-' in '/' + dst
                ents.append([dst, 0o100755 if x else 0o100644, open(src, 'rb').read(), (0, 0)])
    return ents


def build_ramdisk(busybox, firmware=None, root=None):
    init = open(os.path.join(HERE, 'init'), 'rb').read().replace(b'\r\n', b'\n')
    bb = open(busybox, 'rb').read()
    if bb[:4] != b'\x7fELF' or bb[18] != 183:  # EM_AARCH64
        sys.exit('%s is not an arm64 ELF' % busybox)
    ents = [[d, 0o040755, b'', (0, 0)] for d in ('bin', 'dev', 'proc', 'sys', 'tmp', 'mnt', 'config')]
    # static bionic busybox aborts without /dev/urandom before devtmpfs is up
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
    bindir = os.path.join(HERE, 'bin')  # our shell tools (pwrguard, pwrstat, ...)
    for f in sorted(os.listdir(bindir)) if os.path.isdir(bindir) else []:
        data = open(os.path.join(bindir, f), 'rb').read().replace(b'\r\n', b'\n')
        ents.append(['bin/' + f, 0o100755, data, (0, 0)])
    ents.append(['init', 0o100755, init, (0, 0)])
    if firmware:
        ents += firmware_ents(firmware)
    if root:
        ents += root_ents(root)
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


def build_dtb(dtc, rd_size, dts=DTS):
    with tempfile.TemporaryDirectory() as t:
        pre = os.path.join(t, 'ms1.dts')
        run(['cpp', '-nostdinc', '-undef', '-D__DTS__', '-x', 'assembler-with-cpp',
             '-I', os.path.join(SRC, 'include'), '-I', DTSDIR,
             '-I', os.path.join(SRC, 'scripts', 'dtc', 'include-prefixes'), '-o', pre, dts])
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
    ap.add_argument('--busybox', help='static arm64 busybox for the initramfs')
    ap.add_argument('--ramdisk', help='prebuilt ramdisk (e.g. AOSP first stage) used as is')
    ap.add_argument('-o', '--output', default='boot-ms1.img')
    ap.add_argument('--dts', default=DTS, help='board DTS (default: the ms1 one)')
    ap.add_argument('--firmware', help='directory copied to /lib/firmware in the initramfs')
    ap.add_argument('--root', help='directory tree added at the initramfs root')
    a = ap.parse_args()

    image = open(os.path.join(a.build, 'arch', 'arm64', 'boot', 'Image'), 'rb').read()
    if image[56:60] != b'ARMd':
        sys.exit('not an arm64 Image')
    text_offset, image_size = struct.unpack_from('<QQ', image, 8)
    assert text_offset == 0

    if not a.ramdisk and not a.busybox:
        sys.exit('need --busybox or --ramdisk')
    ramdisk = open(a.ramdisk, 'rb').read() if a.ramdisk else build_ramdisk(a.busybox, a.firmware, a.root)
    dtb = build_dtb(os.path.join(a.build, 'scripts', 'dtc', 'dtc'), len(ramdisk), a.dts)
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
