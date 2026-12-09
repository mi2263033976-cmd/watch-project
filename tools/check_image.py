"""烧录镜像地址校验：确认镜像会不会写错区、向量表是否落在镜像内。

背景（2026-12-09 踩坑）：
  Zephyr 默认把应用链接在 0x0，而 Adafruit / nice!nano bootloader 的应用区从 0x26000 开始。
  直接用 Zephyr 生成的 UF2 烧进去，板子从 0x26000 启动，复位向量却仍指向 0x000117F9
  （SoftDevice 区）→ 上电即崩，表现为“没有 USB、没有 BLE、串口也没输出”。

用法：
  python check_image.py <file.uf2|file.hex> [--base 0x26000] [--flash 0x100000] [--ram 0x40000]

退出码：0 通过；1 不通过；2 用法/解析错误

注意：输出保持 ASCII，避免 PowerShell 5.1 的 GBK 控制台把中文打成乱码。
"""

import argparse
import struct
import sys

MAGIC0 = 0x0A324655
MAGIC1 = 0x9E5D5157
RAM_BASE = 0x20000000


def parse_uf2(path):
    mem = {}
    with open(path, "rb") as f:
        while True:
            blk = f.read(512)
            if len(blk) < 512:
                break
            m0, m1, _flags, addr, size = struct.unpack("<IIIII", blk[:20])
            if m0 != MAGIC0 or m1 != MAGIC1:
                continue
            for i, b in enumerate(blk[32:32 + size]):
                mem[addr + i] = b
    return mem


def parse_hex(path):
    mem = {}
    upper = 0
    with open(path, "r", encoding="ascii", errors="ignore") as f:
        for line in f:
            line = line.strip()
            if not line.startswith(":"):
                continue
            raw = bytes.fromhex(line[1:])
            n, addr, rtype = raw[0], (raw[1] << 8) | raw[2], raw[3]
            data = raw[4:4 + n]
            if rtype == 0x00:
                for i, b in enumerate(data):
                    mem[upper + addr + i] = b
            elif rtype == 0x04:
                upper = ((data[0] << 8) | data[1]) << 16
            elif rtype == 0x02:
                upper = ((data[0] << 8) | data[1]) << 4
    return mem


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("image")
    ap.add_argument("--base", default="0x26000")
    ap.add_argument("--flash", default="0x100000")
    ap.add_argument("--ram", default="0x40000")
    args = ap.parse_args()

    base = int(args.base, 0)
    flash = int(args.flash, 0)
    ram = int(args.ram, 0)

    path = args.image
    try:
        mem = parse_uf2(path) if path.lower().endswith(".uf2") else parse_hex(path)
    except Exception as exc:  # noqa: BLE001
        print(f"FAIL  parse error: {exc}")
        return 2

    if not mem:
        print("FAIL  image has no data")
        return 1

    addrs = sorted(mem)
    lo, hi = addrs[0], addrs[-1] + 1
    problems = []

    print(f"image  : {path}")
    print(f"range  : 0x{lo:06X} - 0x{hi:06X}  ({hi - lo} bytes, {len(addrs)} valid)")
    print(f"expect : 0x{base:06X}")

    if lo < base:
        problems.append(
            f"image starts at 0x{lo:06X}, below app slot 0x{base:06X} "
            f"-> would erase SoftDevice / bootloader"
        )
    if hi > flash:
        problems.append(f"image ends at 0x{hi:06X}, beyond flash size 0x{flash:06X}")

    vec = [mem.get(base + i) for i in range(8)]
    if None in vec:
        problems.append(f"no vector table at 0x{base:06X} (image not placed at app slot)")
    else:
        sp = struct.unpack("<I", bytes(vec[0:4]))[0]
        rv = struct.unpack("<I", bytes(vec[4:8]))[0]
        print(f"vectors: SP=0x{sp:08X}  Reset=0x{rv:08X}")
        if not (RAM_BASE <= sp <= RAM_BASE + ram):
            problems.append(
                f"SP=0x{sp:08X} outside RAM 0x{RAM_BASE:08X}-0x{RAM_BASE + ram:08X}"
            )
        if not (rv & 1):
            problems.append(f"Reset=0x{rv:08X} has no Thumb bit (invalid Cortex-M vector)")
        if not (base <= (rv & ~1) < hi):
            problems.append(
                f"Reset=0x{rv:08X} points outside the image "
                f"(image was likely linked at 0x0 but written to 0x{base:06X})"
            )

    if problems:
        print("\nFAIL")
        for p in problems:
            print(f"  - {p}")
        print("\nfix: rebuild with -DCONFIG_ROM_START_OFFSET=0x26000, then repack the UF2")
        return 1

    print("\nPASS  address and vector table agree, safe to flash")
    return 0


if __name__ == "__main__":
    sys.exit(main())
