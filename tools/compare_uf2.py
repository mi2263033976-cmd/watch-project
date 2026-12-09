import struct
import sys


def parse_uf2(path):
    """return dict addr -> byte"""
    mem = {}
    with open(path, "rb") as f:
        while True:
            blk = f.read(512)
            if len(blk) < 512:
                break
            m0, m1, flags, addr, size, blkno, numblk, fam = struct.unpack("<IIIIIIII", blk[:32])
            if m0 != 0x0A324655 or m1 != 0x9E5D5157:
                continue
            data = blk[32:32 + size]
            for i, b in enumerate(data):
                mem[addr + i] = b
    return mem


def main():
    cur_path, new_path = sys.argv[1], sys.argv[2]
    cur = parse_uf2(cur_path)
    new = parse_uf2(new_path)
    if not new:
        print("new image empty")
        return
    addrs = sorted(new)
    lo, hi = addrs[0], addrs[-1] + 1
    print(f"current image blocks: {len(cur)} bytes covered")
    print(f"new image range: 0x{lo:06X} - 0x{hi:06X} ({hi-lo} bytes)")
    same = diff = missing = 0
    first_diff = None
    for a in addrs:
        if a not in cur:
            missing += 1
        elif cur[a] == new[a]:
            same += 1
        else:
            diff += 1
            if first_diff is None:
                first_diff = a
    print(f"same={same}  diff={diff}  missing={missing}")
    if first_diff is not None:
        print(f"first difference at 0x{first_diff:06X}: flash=0x{cur[first_diff]:02X} file=0x{new[first_diff]:02X}")
    # 看应用区首 16 字节（向量表）
    print("flash @0x26000:", " ".join(f"{cur.get(0x26000+i, 0xFF):02X}" for i in range(16)))
    print("file  @0x26000:", " ".join(f"{new.get(0x26000+i, 0xFF):02X}" for i in range(16)))


main()
