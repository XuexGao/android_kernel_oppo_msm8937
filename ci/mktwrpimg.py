#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
把本分支 7.3 内核装进 TWRP 的 ramdisk，重打包成 recovery.img。

用法：
    ci/mktwrpimg.py <twrp原版.img> <Image.gz-dtb> <输出recovery.img>

原理（已对 TWRP 3.7.1_12-4-R9s 原镜像逐字节验证）：
  * TWRP 镜像为 ANDROID! boot header v0，page_size=2048：
        kernel_addr=0x80008000, ramdisk_addr=0x81000000, tags_addr=0x80000100
  * kernel 段 = gzip(Image) + 2 个裸 FDT（与我们的 Image.gz-dtb 同构）
  * ramdisk 段 = gzip(cpio)
  * 镜像尾部 1280 字节是 OPPO 的签名证书（不是 dtb，dt_size=0）

重打包时只替换 kernel 段和 ramdisk 段，其余 header 字段与尾部原样保留。
ramdisk 默认改用 xz(CRC32) 重压：15.2MB vs 原 gzip 24.6MB，
因为我们的内核比 TWRP 的 4.9 大 4.4MB，不改压缩会超 recovery 分区。
内核 CONFIG_RD_XZ=y 且 xz 解码只接受 CRC32 校验（XZ_DEC_ANY_CHECK 未开）。
"""
import os
import struct
import subprocess
import sys
import tempfile
import zlib

PAGE = 2048


def die(msg):
    print("ERROR: " + msg, file=sys.stderr)
    sys.exit(1)


def page_up(n):
    return (n + PAGE - 1) // PAGE * PAGE


def main():
    if len(sys.argv) != 4:
        die("用法: mktwrpimg.py <twrp原版.img> <Image.gz-dtb> <输出recovery.img>")
    base_img, kernel_path, out_path = sys.argv[1:4]

    base = open(base_img, "rb").read()
    if base[:8] != b"ANDROID!":
        die("原镜像不是 ANDROID! boot image")

    (orig_ksize, kaddr, orig_rsize, raddr, ssize, saddr,
     tags, pagesize, hv, osver) = struct.unpack("<10I", base[8:48])
    if pagesize != PAGE:
        die("只支持 page_size=2048（实际 %d）" % pagesize)
    if hv != 0:
        die("只支持 boot header v0（实际 v%d）" % hv)
    if ssize != 0:
        die("原镜像 second_size 非 0，本脚本未处理")

    name = base[48:64]
    cmdline = base[64:576]
    idfield = base[576:608]
    extra = base[608:1632]

    # 拆出原 ramdisk 与尾部
    off = PAGE
    orig_kernel = base[off:off + orig_ksize]
    off += page_up(orig_ksize)
    orig_ramdisk = base[off:off + orig_rsize]
    off += page_up(orig_rsize)
    tail = base[off:]

    print("原镜像: kernel=%d ramdisk=%d tail=%d total=%d" %
          (orig_ksize, orig_rsize, len(tail), len(base)))

    # 新 kernel：必须 gzip 开头 + 尾部带 dtb
    kernel = open(kernel_path, "rb").read()
    if kernel[:3] != b"\x1f\x8b\x08":
        die("Image.gz-dtb 开头不是 gzip")
    if kernel.find(b"\xd0\x0d\xfe\xed") < 0:
        die("Image.gz-dtb 里找不到 dtb")
    print("新 kernel: %d bytes（原 %d）" % (len(kernel), orig_ksize))

    # 新 ramdisk：解压原 gzip cpio → xz --check=crc32 -9 重压
    ramdisk = orig_ramdisk
    try:
        cpio = subprocess.run(["gzip", "-dc"], input=orig_ramdisk,
                              stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                              check=True).stdout
        if cpio[:6] not in (b"070701", b"070702"):
            die("原 ramdisk 解压后不是 newc cpio")
        with tempfile.NamedTemporaryFile(delete=False) as tf:
            tf.write(cpio)
            cpio_path = tf.name
        xz_path = cpio_path + ".xz"
        subprocess.run(["xz", "--check=crc32", "-9", "-T0", "-c", cpio_path],
                       stdout=open(xz_path, "wb"), check=True)
        cand = open(xz_path, "rb").read()
        # 校验：xz 解压回去必须与原 cpio 一致
        chk = subprocess.run(["xz", "-dc", xz_path], stdout=subprocess.PIPE,
                             check=True).stdout
        if chk != cpio:
            die("xz 重压校验失败")
        if len(cand) < len(orig_ramdisk):
            ramdisk = cand
            print("ramdisk: gzip %d -> xz(crc32) %d（解压后 cpio %d）" %
                  (len(orig_ramdisk), len(ramdisk), len(cpio)))
        else:
            print("ramdisk: xz 没变小（%d >= %d），保留原 gzip" %
                  (len(cand), len(orig_ramdisk)))
        os.unlink(cpio_path)
        os.unlink(xz_path)
    except subprocess.CalledProcessError as e:
        die("ramdisk 重压失败: %s" % (e.stderr or b"")[:200])

    # 组装
    out = bytearray()
    out += b"ANDROID!"
    out += struct.pack("<10I", len(kernel), kaddr, len(ramdisk), raddr,
                       0, saddr, tags, pagesize, hv, osver)
    out += name + cmdline + idfield + extra
    out += b"\x00" * (PAGE - len(out))
    out += kernel + b"\x00" * (page_up(len(kernel)) - len(kernel))
    out += ramdisk + b"\x00" * (page_up(len(ramdisk)) - len(ramdisk))
    out += tail
    with open(out_path, "wb") as f:
        f.write(out)

    print("写出 %s: %d bytes (%.2f MiB)" % (out_path, len(out), len(out) / 1048576))
    if len(out) > len(base):
        print("注意：比原 TWRP 镜像大 %.2f MiB，请确认 recovery 分区装得下" %
              ((len(out) - len(base)) / 1048576))

    # 自检：按 boot header 重新解析一遍
    chk = open(out_path, "rb").read()
    assert chk[:8] == b"ANDROID!"
    ks, _, rs, _, _, _, _, ps, _, _ = struct.unpack("<10I", chk[8:48])
    assert ps == PAGE
    o = PAGE
    kk = chk[o:o + ks]; o += page_up(ks)
    rr = chk[o:o + rs]; o += page_up(rs)
    assert kk == kernel, "kernel 段不一致"
    assert rr == ramdisk, "ramdisk 段不一致"
    assert chk[o:] == tail, "尾部不一致"
    print("自检通过：header/段/尾部全部一致")


if __name__ == "__main__":
    main()
